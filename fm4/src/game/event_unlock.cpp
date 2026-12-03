// fm4_unlock_all_events: every career Event List event open, whatever the driver level
// (requested to race ported cars of
// any class in career events).
//
// What gates an event (default.xex 0.0.4.8, FM4ever's own analysis): only the driver level.
//   ForzaUI::CCareerEventSelect (vtable 0x82032564) fills its grid in sub_8250C6B0 from
//     SELECT Events.*, (Level <= %u) AS IsUnlocked, ... FROM Events INNER JOIN CareerEventTypes ...
//     WHERE Events.Id != %d AND Events.Id NOT IN (%s) ORDER BY BannerId, EventOrder
//   (format string 0x82033438), formatted by sub_823AA8C8 (sprintf into a 0x800-byte buffer) with
//   r5 = the profile's Main/Level (sub_82385178 + sub_8243ABD8 at 0x8250C744..0x8250C754), r8 = 500
//   (the opening race, never listed) and r9 = the events of content the player lacks.
//   Events.Level is 0, 1, 5, 10 or 15 (gamedb.slt). The padlock tiles are the rows with
//   IsUnlocked = 0.
// With the switch on, that one query gets 0xFFFF for the level, so IsUnlocked is 1 on every row.
// Nothing else changes: not the profile (Main/Level, XP), not Events.Level in the database (which
// other screens such as the World Tour also read), not results or rewards. Off (the default), the
// hook passes everything through: the Xbox 360 behaviour.
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

REXCVAR_DEFINE_BOOL(fm4_unlock_all_events, false, "FM4",
                    "Every career Event List event is open, whatever the driver level. Results, "
                    "rewards and the profile are unchanged. false = as on the Xbox 360");

REX_EXTERN(__imp__sub_823AA8C8);  // sprintf into a 0x800-byte buffer (out, format, ...)

namespace {
constexpr uint32_t kEventListQuery = 0x82033438;  // "SELECT Events.*, (Level <= %u) AS IsUnlocked, ..."
constexpr uint64_t kAnyLevel = 0xFFFF;
}  // namespace

REX_HOOK_RAW(sub_823AA8C8) {
  if (ctx.r4.u32 == kEventListQuery && REXCVAR_GET(fm4_unlock_all_events)) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_INFO("[events] fm4_unlock_all_events: Event List opened for every level (driver "
                  "level {})",
                  ctx.r5.u32);
    }
    ctx.r5.u64 = kAnyLevel;
  }
  __imp__sub_823AA8C8(ctx, base);
}
