// New car manufacturers (makes) in content packs.
//
// Everything FM4 keeps per make is data the game builds at run time from its database: the make
// table, the dealership's make grid, affinity (the SQL table <prefix>Career_Affinity, keyed by
// GroupId = Data_Car.MakeID), badges, the parts discount. A pack that adds a List_CarMake row - as
// FM4's own 2013 SRT Viper pack adds make 104, and the recomp's shared strings pack adds Bowler,
// Eagle (UK) and Alpine - needs no code. One place cannot cope with a make that has gone again:
//
//   The make table. sub_823CC5A8 loads List_CarMake (sub_823C8FF0: SELECT * ... ORDER BY ID) into
//   a vector of MakeInfo pointers indexed by make id, sized max id + 1, gaps null (vector at
//   table+0x24/+0x28; the table is [db]+0x228, sub_826D1C40). GetMakeInfo sub_823AD3F8 returns
//   vec[id], or null past the end.
//   The affinity page. ForzaUI::CAffinityPage builds its list from
//     SELECT GroupId, XP, ... FROM %sCareer_Affinity caf ORDER BY XP DESC, TimeDriven DESC
//   (format string 0x8204C2F0, formatted by sub_823AA770 in sub_826304C8), and its item binder
//   sub_8262F540 calls GetMakeInfo(GroupId) at 0x8262F744 and reads the make's name handle at
//   +4 without a null check. A profile that earned affinity with a make whose pack was later
//   removed (one of FM4ever's, or one of FM4's own packs) still has that make's Career_Affinity row, so
//   opening the page reads guest address 4: a crash.
//
// The fix keeps the save as it is and hides such rows from the page: when the game formats that
// query, it gets the same text with `WHERE caf.GroupId IN (SELECT ID FROM List_CarMake)` before
// ORDER BY (the statement already joins game tables such as AffinityLevelDef and Data_Car, so
// List_CarMake is visible to it). With every make installed the list is exactly the game's own; a
// make that comes back shows its XP again. sub_823AA770 formats into a 1024-byte buffer
// (sub_8235E168(out, 0x400, fmt, ...)); the rewritten statement stays far below that.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "game/arcade_cars.h"

REX_EXTERN(__imp__sub_823AA770);  // sprintf into a 0x400-byte buffer (out, format, ...)
REX_EXTERN(__imp__sub_824A3C68);  // race end: the raced make's affinity (CRaceRewardsComponent)

namespace {

constexpr uint32_t kAffinityPageQuery = 0x8204C2F0;
constexpr std::string_view kTableClause = " FROM %sCareer_Affinity caf ";
constexpr std::string_view kMakeFilter = "WHERE caf.GroupId IN (SELECT ID FROM List_CarMake) ";

std::once_flag g_once;
uint32_t g_filtered_query = 0;  // guest copy of the rewritten format string, kept for the session

// The game's own format string with the make filter inserted; 0 if it is not the expected text.
uint32_t FilteredQuery(uint8_t* base) {
  std::call_once(g_once, [base] {
    const char* text = reinterpret_cast<const char*>(base + kAffinityPageQuery);
    std::string query(text, strnlen(text, 2048));
    const size_t at = query.find(kTableClause);
    if (at == std::string::npos || query.find("ORDER BY", at) == std::string::npos ||
        query.find("WHERE", at) != std::string::npos) {
      REXLOG_WARN("[makes] affinity page query not as expected; left unchanged");
      return;
    }
    query.insert(at + kTableClause.size(), kMakeFilter);
    const uint32_t block =
        rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(query.size() + 1));
    if (!block) return;
    std::memcpy(base + block, query.c_str(), query.size() + 1);
    g_filtered_query = block;
    REXLOG_INFO("[makes] affinity page lists only makes in List_CarMake (rows of removed makes "
                "stay in the save, hidden)");
  });
  return g_filtered_query;
}

}  // namespace

REX_HOOK_RAW(sub_823AA770) {
  if (ctx.r4.u32 == kAffinityPageQuery) {
    if (const uint32_t query = FilteredQuery(base)) ctx.r4.u64 = query;
  }
  fm4::arcade_cars::OnSqlFormat(ctx, base);  // Quick Race's car list
  __imp__sub_823AA770(ctx, base);
}

// Log only: the affinity update at race end (sub_824A3C68, r3 = the rewards component) credits
// the make in this+0xFC, set at race start from `SELECT MakeId FROM Data_Car WHERE Id=%u`
// (sub_824A4070); the row it writes is <prefix>Career_Affinity GroupId = that make.
REX_HOOK_RAW(sub_824A3C68) {
  uint32_t make;
  std::memcpy(&make, base + ctx.r3.u32 + 0xFC, 4);
  REXLOG_INFO("[makes] race end: affinity of make {}", __builtin_bswap32(make));
  __imp__sub_824A3C68(ctx, base);
}
