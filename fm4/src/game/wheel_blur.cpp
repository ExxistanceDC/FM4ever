// The wheels at speed: the game's switch from the
// 3D rim to a flat picture of it, and what keeps the 3D rim.
//
// What the game does (default.xex 0.0.4.8, from FM4ever's own analysis): each wheel has a blur amount
// b = clamp(|tyre RPM| / MaxRPM, 0, 1), MaxRPM 350 from GlobalCarAttribs.xml's <BlurRim>. From
// b > 0.5 (about 22 km/h) the 3D spokes are dropped and a flat picture of the rim is drawn instead
// (blended to the plain disc by b = 1, about 44 km/h). sub_828F84E8 (r3 the wheel's block, f1 the
// RPM; reached by CCarPresentation vtable 0x821578BC slot 31, SetTireRPM) stores rad/s at [r3+0]
// and b at [r3+4] (a big-endian float) and returns; sub_823165B8 turns b into the pixel shader
// constants c40 / c56 later in the frame.
//
// fm4_real_wheels (ENHANCEMENTS > REAL WHEELS, gpu\shadow_capture.cpp) writes b = 0:
// the 3D rim at every speed, its spokes opaque. The native renderer then draws them
// as a motion blur (d3d12\ wheel_passes.cpp) - sharp spokes at 60 images a second
// would strobe (the wagon-wheel effect). Only while a race's world exists (races,
// replays and the scenes around them): the menus' cars keep the game's own rims.
//
// fm4_rim_blur_scale, the test setting that came first, multiplies the stored b: 1 = the Xbox 360
// behaviour, 0 = always the 3D rim without the blur, 0.25 = the picture takes over at 4x the wheel
// speed. Not a menu row. With both off the hook returns at once, b untouched: the original code path.
#include <algorithm>
#include <cmath>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "gpu/render_rate.h"

REXCVAR_DECLARE(bool, fm4_real_wheels);  // gpu\shadow_capture.cpp

REXCVAR_DEFINE_DOUBLE(fm4_rim_blur_scale, 1.0, "FM4",
                      "Test setting: the wheels' blur amount is multiplied by this - 0 = always "
                      "the 3D rim, 0.25 = the flat rim picture only from 4x the wheel speed, 1 = "
                      "the Xbox 360's behaviour")
    .debug_only();

REX_EXTERN(__imp__sub_828F84E8);  // per-wheel blur amount (block, RPM)

REX_HOOK_RAW(sub_828F84E8) {
  // REAL WHEELS in races and replays only: the menus' cars keep the game's
  // own rims (the renderer's blur is off there too, gpu\shadow_capture.cpp).
  const bool real_wheels = REXCVAR_GET(fm4_real_wheels) && fm4::gpu::GameHasRaceWorld();
  const double scale = real_wheels ? 0.0 : REXCVAR_GET(fm4_rim_blur_scale);
  if (scale == 1.0) {
    __imp__sub_828F84E8(ctx, base);
    return;
  }
  const uint32_t block = ctx.r3.u32;
  __imp__sub_828F84E8(ctx, base);
  const float blur = rex::memory::load_and_swap<float>(base + block + 4);
  const float scaled = std::clamp(blur * float(std::max(scale, 0.0)), 0.0f, 1.0f);
  rex::memory::store_and_swap<float>(base + block + 4, scaled);
}
