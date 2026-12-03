// HDR output: the presented images made for an HDR10 display.
//
// FM4 draws its 3D scene in HDR (the 7e3 float format) and tone-maps it to SDR in one full-screen
// draw, its final composite (Hable's filmic curve with an exposure the GPU measures, the bloom, a
// 16^3 grading LUT, a saturation matrix; hdr_tonemap.hlsl has the details); the HUD and menus are
// drawn over the result. With HDR on, the executor does that draw's work again beside it
// (Executor::RecordHdrToneMap) with a curve that goes on above SDR white up to the display's peak,
// and at the swap puts the game's SDR frame and that HDR scene together (Executor::ComposeHdr):
// the scene where nothing was drawn over it, the HUD and menus at the paper white. The result goes
// to the presenter as an HDR10 signal (Executor::EncodeHdr; the SDK presents it on an HDR10 swap
// chain, GpuSwapSource::hdr10). Off, nothing of this runs: the image is the Xbox 360's.
#pragma once

#include <array>
#include <cstdint>

namespace renderer::exec {

struct HdrOutput {
  bool enabled = false;
  // Nits of SDR white: the HUD, menus and the part of the picture the SDR curve keeps.
  float paper_white_nits = 200.0f;
  // Nits of the display's brightest white: where the highlights' curve ends.
  float peak_nits = 1000.0f;
  // The point of the game's tone curve (its SDR value, 0-1) up to which the HDR picture is the
  // SDR one; above it the highlights' curve takes over with the same slope.
  float knee = 0.8f;
  bool operator==(const HdrOutput&) const = default;
};

// FM4's tone-map draws (default.xex 0.0.4.8): one vertex shader and four pixel shader variants
// (found over 96 frame captures: the race, menus and pause, the showroom and car select with depth
// of field, and two with a vignette), with where each keeps its constants (pixel shader float
// constant registers; from their microcode).
inline constexpr uint64_t kToneMapVertexShader = 0x50FDB5D3AB1CC2D8ull;
struct ToneMapShader {
  uint64_t pixel_shader;
  uint8_t lut_scale, lut_offset;  // .x of each
  uint8_t hable_ab, hable_c;      // A in .y, B in .z; C*B, D*F, D*E, E/F
  uint8_t saturation;             // three rows from here: R, G, B
  int8_t vignette;                // three from here: transform, power (.w), colour (.w strength); -1
};
inline constexpr ToneMapShader kToneMapShaders[] = {
    {0xE97AA211B556A9B3ull, 0, 1, 5, 6, 2, -1},  // races, menus' 3D scenes, pause
    {0x30B67D8B86C37587ull, 2, 3, 19, 20, 4, -1},  // depth of field: showroom, car select
    {0xAE3B2E36FCA4958Dull, 5, 6, 22, 23, 7, 2},   // depth of field and a vignette
    {0x9CDA139F232A8A73ull, 3, 4, 8, 9, 5, 0},     // a vignette
};

// FM4's sun flare (the tracks' `flare_diff_opac_rgba`, SKY_SunFlare: a large textured quad
// drawn last in the scene, added, no depth test; its size and brightness the game's sun
// visibility): the same microcode on every track seen (Laguna Seca, the Alps). In HDR its
// added light keeps the SDR picture's (Executor::RecordSunFlare, hdr_tonemap.hlsl): the
// Xbox 360's sun is a diffuse SDR glow, and its unclipped centre would read as a hard disc.
inline constexpr uint64_t kSunFlareVertexShader = 0x6DED9331BB36D0F4ull;
inline constexpr uint64_t kSunFlarePixelShader = 0x79E7143A85AB2395ull;

// What the display shows for each 10-bit frontbuffer code: the presenter's gamma ramp (as the
// SDK's apply-gamma shaders apply it, rounded to the 10 bits it writes), then an SDR display's 2.2
// power; R, G, B and an unused fourth, per code.
using HdrLinearTable = std::array<float, 1024 * 4>;
// From the guest's PWL ramp (128 entries of R, G, B DC_LUT_PWL_DATA: base in bits 0-15, delta in
// 16-31; 10-bit frontbuffers), or its 256-entry table (DC_LUT_30_COLOR: B, G, R in 10-bit
// fields; 8-bit ones); null: the identity.
HdrLinearTable HdrLinearTableFromPwl(const uint32_t* pwl);
HdrLinearTable HdrLinearTableFromTable(const uint32_t* table);

}  // namespace renderer::exec
