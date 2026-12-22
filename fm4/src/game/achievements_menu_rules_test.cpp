// Unit test of My Profile's ACHIEVEMENTS column rules (game\achievements_menu_rules.h): built only when
// asked for, then run:
//   cmake --build out\fm4 --target fm4_achievements_menu_test
//   out\fm4\fm4_achievements_menu_test.exe          (exit code 0 = every case passed)
#include <cstdint>
#include <cstdio>

#include "game/achievements_menu_rules.h"

using namespace fm4::achievements_menu;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

}  // namespace

int main() {
  // In the column (no rows): A, up and down are taken; BACK stays the game's (it leaves the column).
  Check(TakeAction(true, 0, kAccept), "A is taken in the empty column");
  Check(TakeAction(true, 0, kUp), "up is taken in the empty column");
  Check(TakeAction(true, 0, kDown), "down is taken in the empty column");
  Check(!TakeAction(true, 0, kBack), "BACK reaches the game's menu (it leaves the column)");
  Check(!TakeAction(true, 0, 0x72), "the screen's own buttons are not the menu's to take");
  // Out of the column, or a list with rows: nothing is taken.
  Check(!TakeAction(false, 0, kAccept), "A outside the column is the game's");
  Check(!TakeAction(false, 0, kUp), "up outside the column is the game's");
  Check(!TakeAction(true, 3, kAccept), "A on a list with rows is the game's");
  Check(!TakeAction(true, 1, kDown), "down on a list with rows is the game's");

  // The stack's top entry.
  Check(TopEntry(0x40000000, 0x40000014) == 0x40000000, "one entry: the top is the first");
  Check(TopEntry(0x40000000, 0x40000028) == 0x40000014, "two entries: the top is the second");
  Check(TopEntry(0x40000000, 0x40000000) == 0, "an empty stack has no top");
  Check(TopEntry(0, 0) == 0, "a stack never made has no top");
  Check(TopEntry(0x40000000, 0x40000010) == 0, "a size that is not whole entries is not trusted");
  Check(TopEntry(0x40000028, 0x40000000) == 0, "last before first is not trusted");
  Check(TopEntry(0x40000000, 0x40000000 + kStackEntry * (kMaxStack + 1)) == 0, "a deeper stack than any menu's");

  // The activate: skipped only on the column's own list with no rows (the crash of GitHub issue 179).
  constexpr uint32_t kColumnList = 0x2E6C1000, kOther = 0x2E6C2000;
  Check(!ActivateAllowed(kColumnList, kColumnList, 0, 0), "the column's list never filled: skipped");
  Check(!ActivateAllowed(kColumnList, kColumnList, 0x40010000, 0x40010000), "the column's list emptied: skipped");
  Check(ActivateAllowed(kColumnList, kColumnList, 0x40010000, 0x40010004), "the column's list with a row: the game's");
  Check(ActivateAllowed(kOther, kColumnList, 0, 0), "another list, even empty: the game's");
  Check(ActivateAllowed(kOther, 0, 0x40010000, 0x40010008), "no column made: the game's");
  Check(ActivateAllowed(0, 0, 0, 0), "no list shown: the game's (it returns on an empty stack itself)");

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
