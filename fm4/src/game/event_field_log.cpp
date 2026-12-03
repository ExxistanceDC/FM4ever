// fm4_debug_event_field: logs the AI
// field the career builds for a race.
//
// default.xex 0.0.4.8, FM4ever's own analysis:
//   sub_82492210 (the race setup builder for the career modes) calls
//   sub_82490DE8(r3 = event id, r4 = AI slots (byte +25 of the setup at r9), r5, r6,
//                r7 = the vector it fills, r8, r9 = the race setup, r10).
//   It runs the participants query (format 0x82021660)
//     SELECT Data_Car.Id AS Ordinal,BucketId,ClassID,PerformanceIndex,CountryID,ColorSequence
//     FROM EventParticipants INNER JOIN Data_Car ON EventParticipants.Ordinal=Data_Car.Id
//     WHERE EventID=%u AND %s IsCarInstalled(Data_Car.Id) ORDER BY EventParticipants.Priority
//   resizes the vector to r4 entries of 48 bytes (sub_8248EDC0) and loops until r4 entries are
//   filled (0x82490F90..0x82491194), taking a row only while its bucket's count (player counted in
//   bucket 0) is below the setup's byte +154 + bucket * 120, and stepping the record set with its
//   vtable +172 after every row.
//   Entry: +0 AI driver id, +8 car id (Ordinal), +12 CountryID, +16 class, +20 PI (float),
//   +24 ColorSequence, +40 bucket (byte).
//   Seen (World Tour event 200, 7 drivers): r4 = 7, caps 16 per bucket; 8 rows gave
//   the first 7 by Priority, 3 rows gave 7 cars (the record set steps round: 3 + 2 + 2).
// fm4_debug_event_field_from swaps the event id the function gets (its participants query, its
// CanDupPlayerCar and TargetClass reads), so a reachable race shows another event's field.
// Off (the default) the hook only calls through.
#include <cstdint>
#include <string>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "guest_call.h"
#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_event_field, false, "FM4",
                  "Debug: log the AI cars the career picks for each race");
FM4_DEV_CVAR_INT32(fm4_debug_event_field_from, 0, "FM4",
                   "Debug: the career race takes its AI cars from this event's participant rows "
                   "instead of its own (0 = off; with fm4_debug_event_field)");

REX_EXTERN(__imp__sub_82490DE8);  // career: fill the AI field of an event from EventParticipants

REX_HOOK_RAW(sub_82490DE8) {
  if (!REXCVAR_GET(fm4_debug_event_field)) {
    __imp__sub_82490DE8(ctx, base);
    return;
  }
  if (const int32_t from = REXCVAR_GET(fm4_debug_event_field_from); from > 0) {
    REXLOG_INFO("[eventfield] event {}: AI cars taken from event {} (fm4_debug_event_field_from)",
                ctx.r3.u32, from);
    ctx.r3.u64 = uint32_t(from);
  }
  const uint32_t event = ctx.r3.u32;
  const uint32_t slots = ctx.r4.u32 & 0xFF;
  const uint32_t vec = ctx.r7.u32;
  const uint32_t setup = ctx.r9.u32;
  __imp__sub_82490DE8(ctx, base);
  using fm4::guest::Load32;
  const uint32_t begin = Load32(base, vec), end = Load32(base, vec + 4);
  std::string wanted;
  for (uint32_t b = 0; b < 4; ++b) {
    wanted += std::to_string(base[setup + 154 + b * 120]) + (b < 3 ? "/" : "");
  }
  const uint32_t n = end >= begin ? (end - begin) / 48 : 0;
  REXLOG_INFO("[eventfield] event {} slots {} bucket caps {} -> {} entries", event, slots, wanted, n);
  std::string cars;
  for (uint32_t i = 0; i < n && i < 32; ++i) {
    const uint32_t e = begin + i * 48;
    cars += " " + std::to_string(Load32(base, e + 8)) + "/b" + std::to_string(base[e + 40]) +
            "/c" + std::to_string(Load32(base, e + 16)) + "/ai" + std::to_string(Load32(base, e));
  }
  REXLOG_INFO("[eventfield] event {} cars (id/bucket/class/driver):{}", event, cars);
}
