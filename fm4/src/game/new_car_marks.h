// The make tiles' "new car" answers kept between steps (GitHub issue
// 31). A base-port fix, on in every build; fm4_new_car_mark_cache =
// false (hidden) gives the game's own query on every call back.
//
// The manufacturer list asks, for every make tile on screen and on every step, whether the make has a DLC car the
// player has not looked at yet (the tile's "new" mark). Each ask is one statement over the whole car table:
//   SELECT COUNT() FROM Data_Car WHERE MakeID=<make> AND IsCarOnDisc(Id)=0 AND IsCarVisible(Id) AND
//     IsDrivableCar(Id)=1 AND Id NOT IN (SELECT rowid & 4294967295 FROM <prefix>ContentSeen WHERE (rowid >> 32)=1)
// Neither table has an index that helps (Data_Car none on MakeID; the content-seen list is searched by a shifted
// rowid), so each ask reads the car table and the player's whole content-seen list, which grows with what the
// player has owned and looked at. With a big garage (a few hundred cars) that is about 2.5 ms an ask and about 7 asks
// a step: most of a 28 ms step. The answers do not change while the player scrolls.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_8240B4C0  (make id) -> the count above; 0 without a signed-in profile. Its only effects are that statement
//                 (CDatabase::Query through the database's vtable +24) and its own temporary strings. Its only
//                 caller is the make tiles' data source sub_8257F5C0 (property 6: the "new" mark = count > 0).
//   sub_8285E4F0  CDatabase::Query (out, db, sql): the game's statements (game\benchmark.cpp's hook calls
//                 Statement below). The game's other way to run a statement is sub_828540C8 (sqlite3_prepare,
//                 step, finalize on a formatted text; reached through a vtable); SQLite's own sqlite3_exec runs only
//                 inside those statements.
//   sub_82420B40  rebuilds the content table that IsCarOnDisc / IsCarVisible / IsDrivableCar read (after a package
//                 mount, a patch, a licence update).
//   SQLite 3.6.19 sqlite3_step sub_82C15FA0, sqlite3_open sub_82C158A8, sqlite3_close sub_82C08000. The game's code
//                 calls step only from its two runners; the rest of its SQLite calls are open / close, create
//                 function / collation, config and the column / value / result accessors (no blob or backup
//                 writes).
//
// Why it stays exact: an answer is reused only while nothing it reads can have changed. A generation number moves
// before and after every statement that is not one plain SELECT (any write, DDL, ATTACH, PRAGMA, transaction),
// every sub_828540C8 statement, every sqlite3_step outside the two runners, every database open or close, every
// content-table rebuild, and every go-to-scene call (sub_8298E128; a "back" is none, so this is only a second
// guard). An answer is reused only in the generation it was read in, and an ask that a change overlapped is not kept.
// So a car looked at in a make's car list, a DLC package mounted, or a profile signed in always gives a fresh ask.
// Development switch fm4_debug_new_car_mark_verify: every ask runs the game's statement and compares it with the
// kept answer.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::new_car_marks {

// Around one CDatabase::Query call (r5 = the statement's text): a statement that may write moves the generation
// before and after it runs.
class Statement {
 public:
  Statement(const PPCContext& ctx, const uint8_t* base);
  ~Statement();
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

 private:
  bool write_ = false;
};

// The go-to-scene hook: moves the generation, and logs one line when the make tiles asked since the last scene
// (in verify mode also every 10 s while they ask).
void OnScene();

}  // namespace fm4::new_car_marks
