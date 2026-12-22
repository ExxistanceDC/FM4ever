// My Profile's ACHIEVEMENTS column: which of the game's menu presses are taken while the column is open,
// and when the menu's activate is skipped. Pure logic on values read from guest memory (game\achievements_menu.cpp
// reads them); game\achievements_menu_rules_test.cpp checks it.
//
// The column has no rows (the page drawn over it lists the achievements), so the game's menu has nothing to move to
// or select. Its input (CMenuCtrl sub_8263EA88) reads, in context 8 (the keyboard's keys arrive as the keyboard's
// pad, so they are read the same way): ACCEPT 0x42 (A) -> the menu
// list's activate (+0x6C vtable +0x24, sub_82648E98); BACK 0x45 -> the menu's back; UP 0x50 / DOWN 0x53 -> the
// column list's step. The activate takes the list shown (the top of its stack, +0xC0 {first, last} of 0x14-byte
// entries, +0x10 of each the list), asks it for the row at the cursor (list vtable +8), casts it (sub_82389560) and
// reads the result's +4 (sub_82999FA8): with no rows that is null, and the read of 0x00000004 crashed the game
// (GitHub issue 179: lr 82648F60, r3 = 0).
#pragma once

#include <cstdint>

namespace fm4::achievements_menu {

// CMenuCtrl's input: the menu actions it reads (context 8).
constexpr uint32_t kMenuContext = 8;
constexpr uint32_t kAccept = 0x42, kBack = 0x45, kUp = 0x50, kDown = 0x53;

// A menu action is taken before the game's input reads it (a consuming read: the game then reads nothing) while the
// column is open and the column list shown has no rows. BACK stays the game's: it leaves the column, and the page
// goes with it (the button bar's B BACK).
constexpr bool TakeAction(bool in_column, uint32_t rows, uint32_t action) {
  return in_column && rows == 0 && (action == kAccept || action == kUp || action == kDown);
}

// The menu list's stack (+0xC0 {first, last}): the address of the top entry, 0 when the stack is empty or not sane.
constexpr uint32_t kStackEntry = 0x14, kEntryList = 0x10, kMaxStack = 64;
constexpr uint32_t TopEntry(uint32_t first, uint32_t last) {
  return first && last > first && (last - first) % kStackEntry == 0 && last - first <= kStackEntry * kMaxStack
             ? last - kStackEntry
             : 0;
}

// The activate runs unless the list shown is the column's own list (`column_list`, 0 = no column made) and its rows'
// vector {rows_first, rows_last} is empty: then there is no row to select and the game's activate would read through
// null. Any other list, or the column with rows, keeps the game's activate.
constexpr bool ActivateAllowed(uint32_t shown_list, uint32_t column_list, uint32_t rows_first, uint32_t rows_last) {
  return !(shown_list && shown_list == column_list && rows_last <= rows_first);
}

}  // namespace fm4::achievements_menu
