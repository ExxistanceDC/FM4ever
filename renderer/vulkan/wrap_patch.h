// Cylindrical wrapping of interpolated coordinates without the geometry
// shader: a test switch of the Vulkan backend, off by default.
//
// The translator's wrap geometry shader (SDK patch 0098, FM4's car body shaders flag
// their sky map's azimuth in SQ_WRAPPING) moves each flagged component of a triangle's
// second and third vertex by whole units to within 0.5 of the first vertex's, v -
// round(v - v0), so the interpolation goes the short way round. A geometry shader is
// costly (28 % of the scene pass on the RTX 5080; on the Steam Deck its stage took 256
// VGPRs and 44 KB of LDS). By default the Vulkan backend does the same in the vertex and
// pixel shaders, on the SPIR-V the backend made from the DXBC (the vertex shader writes
// a copy of each flagged component to a location of its own, the pixel shader reads it):
// - kBarycentric (VK_KHR_fragment_shader_barycentric): the pixel shader reads the copy as the
//   triangle's three vertex values (PerVertexKHR), makes the geometry shader's decision for the
//   triangle and, only where it moves a vertex (a triangle across the seam), replaces the
//   interpolated value by the moved values weighted with the barycentrics (BaryCoordKHR). Every
//   other triangle keeps the hardware's interpolation, the same as with the geometry shader; on
//   the seam's triangles the result differs only in rounding (the driver's interpolation against
//   the shader's sum; and where the vertex the driver numbers first is another than the geometry
//   shader's first - triangle strips - by a whole unit, the same place on the wrapped map).
// - kDerivative (any device): the copy is fract(v + 0.5), interpolated as usual; the pixel shader
//   takes it (less 0.5) where it changes over the pixel quad less than half as fast as the value
//   itself (the seam lies across the value's triangle, not the copy's). Same elsewhere; on the
//   seam a whole unit and rounding apart; a triangle spanning about half a unit can choose the
//   other way round than the geometry shader would.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace renderer::vulkan {

enum class WrapMode : uint32_t { kGeometryShader = 0, kBarycentric = 1, kDerivative = 2 };

// FM4_VULKAN_WRAP_PS: unset or 1 barycentric (the default; the geometry shader where the device lacks
// VK_KHR_fragment_shader_barycentric), 0 the geometry shader, 2 derivative (a test). Read once.
WrapMode WrapModeFromEnvironment();

struct WrapComponent {
  uint32_t location = 0;      // the interpolator's location between the two stages
  uint32_t component = 0;     // 0-3
  uint32_t new_location = 0;  // the copy's location (a free one)
};

// Patches a linked vertex / pixel shader pair (their SPIR-V as it goes to the driver). False with
// `error` set when the modules are not in the form expected (then neither is changed). `notes`: the
// less common forms it met (whole-vector loads or stores of the interpolator), for the log.
bool PatchWrap(WrapMode mode, const std::vector<WrapComponent>& components, std::vector<uint32_t>* vertex,
               std::vector<uint32_t>* pixel, std::string* error, std::string* notes = nullptr);

}  // namespace renderer::vulkan
