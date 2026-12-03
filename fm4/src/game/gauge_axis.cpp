// Cockpit gauge needles that swing into the dial on angled clusters. An original FM4 bug,
// fixed in the base port: no setting.
//
// What the game does (default.xex 0.0.4.8, FM4ever's own analysis; the evidence is):
// a cockpit model's header (serialized by sub_82887E18: ShaderVersion, Emitters, DriverControls,
// StartLOD / EndLOD, "Gauges", ...) holds 15 analog gauge records (Speed, Tach, Fuel, Boost, OilTemp,
// OilPressure, WaterTemp, Volt, GaugeA-F, Power), read by sub_82876EF0, each by sub_82875628 into a
// 0x30-byte record: GaugePivot (vector, +0x00), GaugeAxis (vector, +0x10), MaxRotation (float radians,
// +0x20). In the .carbin they are the 9 floats at model block offset 0x108 + 36 * i. The needle part
// <gauge>_min is drawn rotated by param * MaxRotation about the axis through the pivot.
//
// The stored axis is the needle's true rotation axis with z negated: the model's <gauge>_min /
// <gauge>_mid / <gauge>_max needles (the needle drawn at three positions) are exact rotations of each
// other about (x, y, -z) of the record in 95 of the 116 tilted gauges of the disc and DLC cockpits
// (|axis x| > 0.05, needles a rigid rotation to 1 mm; within 2 degrees), and never about the axis the
// game uses. The game rotates about (-x, y, -z): measured in two F10 dumps of the Ford GT (2005), whose
// speedometer faces the driver (axis x 0.275) - all four of its needles, in both frames, turn about the
// record's axis with x and z negated, through the pivot. On a dial that faces straight back (x ~ 0)
// that is right; on an angled one the axis is mirrored, 2 asin|x| off the dial's normal (32 degrees on
// the GT's speedometer), so the needle tilts out of the dial's plane as it turns and sinks behind the
// face: on the GT from about 100 mph (needle 12 mm proud of the face at rest, 20 mm behind it at the
// top of the scale). 54 cockpits have a gauge more than 10 degrees off (Fiesta, MiTo, TT RS, NSX,
// Camaro Z28 '70, GT40, Esprit, ...).
//
// The fix negates the record's axis x as it is read, so the game's (-x, y, -z) is the meshes' (x, y,
// -z). Pivot, MaxRotation and the needles' sweep are unchanged. sub_82875628 has one caller (the gauge
// list, sub_82876EF0, whose only caller is the model header's serializer sub_82887E18, called through a
// function pointer at 0x82143D70); the game uses it to load models. Exterior models carry the default
// record (axis 0, 1, 0), which the negation leaves as it is.
#include <atomic>
#include <cstdint>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

REX_EXTERN(__imp__sub_82875628);  // one gauge record (r3 record, r4 stream, r5 name)

namespace {

constexpr uint32_t kGaugeAxisX = 0x10;  // GaugeAxis.x in the 0x30-byte record

}  // namespace

REX_HOOK_RAW(sub_82875628) {
  const uint32_t record = ctx.r3.u32;
  __imp__sub_82875628(ctx, base);
  const float x = rex::memory::load_and_swap<float>(base + record + kGaugeAxisX);
  rex::memory::store_and_swap<float>(base + record + kGaugeAxisX, -x);
  static std::atomic<int> logged{0};
  if (x != 0.0f && logged.fetch_add(1) < 16) {
    REXLOG_INFO("[gauge] needle axis x {:.4f} -> {:.4f} (record {:08X})", x, -x, record);
  }
}
