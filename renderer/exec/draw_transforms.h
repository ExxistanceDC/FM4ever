// What a guest draw's transforms say (the camera, the object's World), for the temporal upscaler's
// motion vectors (exec\upscale.h: its camera, each object matched to the frame before) and the
// real-wheel blur (exec\wheel_passes.cpp: a rim's turn between two frames, its turned copies).
// Motion interpolation was built on these and removed; its in-between
// images and their corrections are gone, keeps the findings.
//
// What a draw tells comes from its vertex shader's
// float constants, by FM4's register conventions:
//   cars (A)    c0-c3 World*View*Proj, c8-c11 World - rows of row-vector (v * M) matrices;
//   track (B)   c128-c131 WorldViewProj, c140-c142 World - rows of column-vector (M * v) matrices.
// Their view-projection is WVP * inverse(World); the draws using one are a view (ViewKind). The
// main view is the perspective one on the screen; its depth buffer is the main depth buffer. A
// race frame's other views: the rear-view mirror, the reflection cube map's faces (3 a frame) and
// top-down shadow maps, drawn before the main pass.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace renderer::exec {

// Rolling wheels' shading. A copy of a rim
// turned back about its axle (the real-wheel blur, TurnedCopy) is turned by its clip correction;
// its vertex shader still computes world position, normal and shadow-map lookup from the frame's
// World, so its shading - the sun, the arch's shadow, reflections - would turn with it. The copy
// therefore adds deltas to these lanes (DxbcShaderTranslator::set_delta_lanes) so that the shader
// sees the turned World at the frame's position: c8-c10 .xyz (the World's rotation columns),
// c12-c14 .xyz (the normal rows), c43 (a quaternion of the World's rotation) and c123.xy (a tyre's
// down in its own space), for the vertex shaders TurnShadingOf knows only.
struct TurnLane {
  uint32_t constant, component;
};
constexpr uint32_t kTurnLaneCount = 24;
constexpr TurnLane kTurnLanes[kTurnLaneCount] = {
    {8, 0},  {8, 1},  {8, 2},  {9, 0},  {9, 1},  {9, 2},  {10, 0}, {10, 1},
    {10, 2}, {12, 0}, {12, 1}, {12, 2}, {13, 0}, {13, 1}, {13, 2}, {14, 0},
    {14, 1}, {14, 2}, {43, 0}, {43, 1}, {43, 2}, {43, 3}, {123, 0}, {123, 1}};
constexpr uint32_t kTurnWorldLane = 0, kTurnNormalLane = 9, kTurnQuaternionLane = 18,
                   kTurnDeformLane = 22;
// The vertex shaders of turning wheel parts whose every use of their constants is accounted for
// (disassembly with fpk translate / FPK_DISASM; the parts listed by World over the player's dumps):
//   kWorldNormal: World c8-c11 (world = x c8 + y c9 + z c10 + c11), normal rows c12-c14 (world
//     normal = n.x c12 + n.y c13 + n.z c14; the inverse transpose of a scaled World), the shadow
//     map lookup c48-c51 and the top-down maps c32-c35 from the world position, the eye c47; object
//     space data otherwise (C00542278E7CCC25 scales the object by c59 first).
//     BBD01C26B1C45733: the 3D rim, brake disc and the blurred rim picture (frame 9998 draws
//     650-673, 954-957); C00542278E7CCC25 and 918AF0171F6F6F4A: other cars' rims.
//   kWorldQuaternion: World c8-c11 as above; the tangent frame is the vertex's quaternion times
//     c43, a quaternion (x, y, z, w; Hamilton) of the World's rotation: a part turned by R in its
//     own space has c43 * q(R) (frame 9998: draws 682 and 686 of one wheel, unturned tyre and
//     turned part, c43 equal to that within 1e-5). 7B69DF9819BBA422.
//   kWorldNormalDeform: as kWorldNormal (World c8-c11, normal rows c12-c14), and the tyre is
//     deformed in its own space - the flattened contact patch - towards c123.xy: the car body's up
//     (its World's c9) in the tyre's own space, y and z normalized (frame 9998, draws 674-680, all
//     four wheels within 1e-4), so it stays at the bottom as the tyre spins; c120, c122, c133 the
//     tyre's size and load. 6F4E8AB8EBF295C1, 8317040277B5F496.
// Not listed (their turn stays in the clip correction only): E803527E29EC0BD8 and
// F2E1966AFEA0615A (c44-c46, c56: not accounted for).
enum class TurnShading : uint8_t { kNone, kWorldNormal, kWorldQuaternion, kWorldNormalDeform };
TurnShading TurnShadingOf(uint64_t vertex_shader);

// Column-vector 4x4 (clip = m * v), row-major.
struct Mat4 {
  double m[4][4] = {};
  static Mat4 Identity();
};
Mat4 operator*(const Mat4& a, const Mat4& b);
// False when singular.
bool Invert(const Mat4& in, Mat4* out);

// The real-wheel blur: a rim's spokes are drawn as several
// copies, each turned a little further back about the axle, and averaged. The draws it applies to:
// the wheel vertex shaders (WheelBlurVertexShader: a rim at the car's top detail and at the lower
// ones) and the pixel shaders of the spokes (36DF...) and a small spoke part (F8CD...); the barrel,
// brake disc and hub keep their single draw.
bool WheelBlurVertexShader(uint64_t vertex_shader);
bool WheelBlurPixelShader(uint64_t pixel_shader);

// The shadow under each car: FM4 darkens the ground under a car with a block of draws
// after the track and before the cars (frame 7049 of the Amalfi benchmark replay: draws 1608-1733,
// 7 cars): a stencil box around the car's footprint, a dark blob quad masked by it, and the car's
// parts flattened onto the ground. The box and the quad are world-space geometry (the footprint's
// corners in c4-c13, the camera's view-projection in c0-c3) and the flattened parts carry the car's
// World with a degenerate projection, so none of them can be matched to the frame before as an
// object: the upscaler gives them no motion of their own (SceneUpscale::DrawMotion), the road's
// from the depth.
//   0A182E9DA8E45F73: the stencil box; A18507753B3C6731: the blob quad (64x64 texture,
//   over-blended, stencil 128); 16F25D856B5CA825: a second stencil box from a vertex buffer of
//   world positions; pixel shader 248CBDF02EEBD66F: the flattened parts (vertex shaders
//   CC292E3F829D24CC, E803527E29EC0BD8, F2E1966AFEA0615A; multiply blend, no depth test, stencil
//   128), and some boxes.
struct DescribedDraw;
bool GroundShadowDraw(const DescribedDraw& d);
// The replay motion blur's pixel shader: a full-screen pass right after the scene's
// resolve in replays, the photo mode and the pre-race intro.
constexpr uint64_t kGameMotionBlurPixelShader = 0x4746CAD32EF168CFull;
// The road's speed blur: the pass that rebuilds the asphalt's grain
// texture from the sharp map (tf0) and pre-smeared strips (tf1-tf4). Pixel constant 5 holds their shares: x, y, z the
// three smear lengths, rising with the camera's speed, w the sharp map. Every road material reads what it writes.
constexpr uint64_t kRoadBlurPixelShader = 0x79B4914F27ECEC73ull;
constexpr uint32_t kRoadBlurSharesConstant = 5;

// What the upscaler and the real-wheel blur need of a guest draw.
struct DescribedDraw {
  enum Family : uint8_t { kOther, kCar, kTrack };
  Family family = kOther;
  bool screen_space = false;  // PA_CL_VTE_CNTL vtx_xy_fmt: XY already in screen space
  bool depth_test = false;
  uint32_t depth_base = 0;  // EDRAM tile of the depth buffer (when depth_test)
  // Its viewport's area in guest pixels (0: not known): the main pass covers the screen, a mirror
  // a small render target (FindViews).
  uint32_t viewport_area = 0;
  uint32_t buffer = 0;      // the indirect buffer the draw came from (0: the ring buffer)
  uint32_t index = 0;       // the draw's position in its frame (reports)
  uint64_t vertex_shader = 0;  // its hash (reports)
  uint64_t pixel_shader = 0;   // its hash (the real-wheel blur's spokes)
  Mat4 wvp, world;          // kCar / kTrack
  // The bits of c0-c3 and of c128-c131 when the shader reads them (0: not read): a draw of
  // another shader with an object's WorldViewProj - its depth pre-pass, the driver drawn in the
  // car's space - gets exactly the object's motion.
  uint64_t transform_key[2] = {};
  // A skinned mesh (a dynamically indexing shader with the car family's registers: the driver):
  // it moves with its car, not by a match of its own (its command buffer is another each frame).
  bool skinned = false;
  // The turn lanes (kTurnLanes) the vertex shader reads (bit i: lane i), and their values.
  uint32_t turn_reads = 0;
  float turn_values[kTurnLaneCount] = {};
  // Temporal upscaling: a scene draw (jittered), and whether it drew the motion vector
  // variant (fpk's FPK_UPSCALE_REPORT).
  bool upscale_scene = false, upscale_motion = false;
};

// Describes a draw from its vertex shader's float constants: `constants` = c0-c255 as the guest
// set them (4 dwords each), `used` = the shader's float constant bitmap (c0-c255), `dynamic` = it
// indexes them dynamically (then which ones it reads is unknown).
DescribedDraw DescribeDraw(const uint32_t* constants, const uint64_t used[4], bool dynamic);

// A turned draw shaded turned: the deltas (`delta`, kTurnLanes) that make its vertex
// shader see its World turned by `turn` (a world-space rotation) at the frame's position - the
// rotation columns and normal rows turned, the World's quaternion times the turn in the part's own
// space (inverse(World) * turn * World, as the World may hold a scale or a mirror). False, nothing
// set, when its vertex shader is not one TurnShadingOf knows or does not read what that needs.
bool TurnLaneDeltas(const DescribedDraw& d, const double turn[3][3], float delta[kTurnLaneCount]);

// How a wheel part turned between two frames (its Worlds `before` and `now`), when it rolls: the
// unit world-space `axis` (now's axle, signed so that rolling forward turns by a positive angle)
// and the signed `angle` (radians, whole turns included) it turned about it. The part's
// translation tells the roll: distance / 0.33 m is the turn that fits the two orientations, measured
// after the axle's own swing between the frames (the car's yaw, the steering) is taken out. False
// when it does not roll (no motion, no axle along up x the motion).
bool WheelSpin(const Mat4& before, const Mat4& now, double axis[3], double* angle);

// Whether two wheel Worlds are on the same side of the car: their axles (the rotation's first
// column, the part's x axis) point the same way - a left and a right wheel are mirrored.
bool SameSideWheel(const Mat4& a, const Mat4& b);

// The main view's view-projection of a frame's draws (clip = vp * world position), its depth
// buffer (~0u: none) and lens (vertical field of view in radians, near and far plane distances):
// the camera of temporal upscaling. False: no main view.
bool MainViewProjection(const std::vector<DescribedDraw>& draws, Mat4* vp,
                        uint32_t* depth_base = nullptr, double lens[3] = nullptr);

// The same, with the depth range most of the main view's draws use (for a pass that reads positions
// back from the depth buffer): the main view's draws can differ in their near plane alone - the
// cockpit camera draws the player's car at 0.07 m and the world at 0.3 m - which MainViewProjection
// takes for one view (the near plane sits in the translation, beside the world's large coordinates)
// and answers with the first. False: no main view.
bool MainViewProjectionOfMost(const std::vector<DescribedDraw>& draws, Mat4* vp, uint32_t* depth_base = nullptr);

// The main view's camera: its eye and forward axis (world space). False: no perspective main view.
bool MainCamera(const std::vector<DescribedDraw>& draws, double eye[3], double forward[3]);

// The eye of the frame's reflection cube faces (FM4 renders the cube about the car the camera follows:
// frame 20051's six faces at that car's origin + 0.5 m up). False: no reflection view.
bool ReflectionCentre(const std::vector<DescribedDraw>& draws, double centre[3]);

// A frame's views as text, one a line (debugging; fpk's FPK_VIEWS=1): kind, draws, depth buffer,
// the camera's eye and forward axis.
std::string DescribeViews(const std::vector<DescribedDraw>& draws);

// The views a frame's car and track draws are seen in, told apart by their view-projections.
enum class ViewKind : uint8_t {
  kMain,        // the perspective view on the screen, on its depth buffer (the main pass)
  kMirror,      // other perspective views (the rear-view mirror)
  kReflection,  // square 90-degree views (the faces of the reflection cube map)
  kShadow,      // orthographic views (shadow maps)
};

// A real-wheel blur copy's correction: clip' = m * clip, and the deltas added to its turn lanes
// (kTurnLanes) so that it is shaded turned.
struct DrawCorrection {
  float m[4][4];
  float lane_delta[kTurnLaneCount];
};

// The correction that draws `d` turned by `angle` (radians) about `axis` (a unit world-space
// direction through the part's origin) at its own position, camera and frame - a copy of the
// real-wheel blur - and shaded turned (TurnLaneDeltas). False when its vertex shader is not one
// TurnShadingOf knows or its transforms cannot be inverted.
bool TurnedCopy(const DescribedDraw& d, const double axis[3], double angle, DrawCorrection* out);

}  // namespace renderer::exec
