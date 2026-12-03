// The race loading screen wide: its HUD draws placed in a wide frame and the gradient
// over its background picture's edges. The maths is exec\loading_layout.h; recognition (the
// picture's texture hash) is with the dealership screens' keys in dealership.cpp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/graphics/registers.h>
#include <rex/logging.h>

#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

namespace renderer::exec {

using namespace rex::graphics;

void Executor::LogLoading() {
  loading_logged_ = hud_loading_;
  if (hud_loading_) {
    const dealership::Frame f = dealership::FrameOf(hud_squeeze_);
    REXLOG_INFO("[hud] the race loading screen layout: wide (factor {:.3f}; the right-hand group "
                "at {:.0f} of {:.0f})", hud_squeeze_, f.left + f.block, f.width);
  } else {
    REXLOG_INFO("[hud] the race loading screen layout ends (factor {:.3f})", hud_squeeze_);
  }
}

Executor::DealerMap Executor::LoadingSceneComposite(const DrawInput& input) {
  // RUN BENCHMARK's loading screen fades out over the replay already running
  // behind it (the race's fades to black first, fault 10). Its camera is 16:9
  // until the screen is dismissed (aspect.cpp CameraAt16x9); laid out wide,
  // these frames showed it stretched to the frame's width, then at 16:9 once
  // the layout ended, then wide again with the sides fading in. The composite
  // at its own size in the middle, as the frames after the layout show it.
  const loading::SceneMiddle m = loading::SceneInMiddle(hud_squeeze_);
  // Whole guest pixels, the same for the composite and its black copies (no gap, no overlap).
  const float c0 = m.c0, c1 = m.c1;
  DealerMap out;
  out.round_clip = true;
  if (loading_scene_side_) {
    out.map = HudMap{1.0f, 0.0f};
    out.clip0 = loading_scene_side_ == 1 ? 0.0f : c1;
    out.clip1 = loading_scene_side_ == 1 ? c0 : 1280.0f;
    return out;
  }
  out.map = HudMap{m.a, m.b};
  out.clip0 = c0;
  out.clip1 = c1;
  loading_scene_squeeze_ = {true, out.map.a, out.map.b, int32_t(c0), int32_t(c1)};
  // The black copies: the composite's own draw with its colour blended to nothing (its alpha as
  // the composite's), drawn after it (DrawOrTestUnpatched).
  loading_scene_black_.Keep(input);
  RegisterFile& regs = *loading_scene_black_.regs;
  reg::RB_BLENDCONTROL blend;
  blend.value = regs[XE_GPU_REG_RB_BLENDCONTROL0];
  blend.color_srcblend = xenos::BlendFactor::kZero;
  blend.color_destblend = xenos::BlendFactor::kZero;
  blend.color_comb_fcn = xenos::BlendOp::kAdd;
  regs[XE_GPU_REG_RB_BLENDCONTROL0] = blend.value;
  loading_scene_sides_pending_ = true;
  static bool logged = false;
  if (!logged) {
    logged = true;
    REXLOG_INFO("[hud] the race loading screen over a 16:9 3D view: the scene in the middle "
                "(columns {:.0f}-{:.0f} of 1280), black beside it", c0, c1);
  }
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu: the scene's composite in the 16:9 middle (x %.0f..%.0f)\n",
                 input.index, c0, c1);
  }
  return out;
}

Executor::DealerMap Executor::LoadingAnchor(const DrawInput& input, const DxbcShader& vs,
                                            const HudShader& hud,
                                            const draw_util::Scissor& scissor) {
  using namespace loading;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  const Frame f = FrameFor(hud_squeeze_, loading_options_);
  const float k = f.k;
  DealerMap out;
  // One of the gradient's strips: the darkening again, over a column of the picture's edge.
  if (loading_strip_side_) {
    const Strip s = GradientStrip(f, loading_options_, kLoadingStrips, loading_strip_,
                                  loading_strip_side_ == 2);
    out.map = HudMap{1.0f, 0.0f};  // the full-screen panel stretched over the whole frame
    out.clip0 = s.u0 / k;
    out.clip1 = s.u1 / k;
    out.round_clip = true;
    // The outermost strips reach a little past the picture's edge (over the black beyond), so the
    // rounding leaves no column of it uncovered.
    if (loading_strip_ == 0 && loading_strip_side_ == 1) out.clip0 -= 2.0f;
    if (loading_strip_ == 0 && loading_strip_side_ == 2) out.clip1 += 2.0f;
    return out;
  }
  const uint32_t key = hud.texcoords_c20 ? DealershipKey(input) : 0;
  HudExtent e{};
  const bool known = hud.placement != HudPlacement::kViewport &&
                     hud.placement != HudPlacement::kCentred &&
                     HudDrawExtent(input, vs, hud.placement, scissor, &e, false);
  const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
  const Part part = known ? Classify({e.x0, e.x1, e.y0, e.y1}, flat, key == kLoadingPicture)
                          : Part::kCentre;
  const Placement p = Place(part, known ? Extent{e.x0, e.x1, e.y0, e.y1} : Extent{640, 640, 360, 360},
                            f, loading_options_);
  out.map = HudMap{p.s / k, p.t / k};
  out.clip0 = p.clip0 / k;
  out.clip1 = p.clip1 / k;
  // What keeps the next frame laid out as the loading screen
  // once its picture is gone. FM4_DEBUG_LOADING_FADE=off
  // (test aid): the layout ends with the picture, as earlier
  static const bool fade_off = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_LOADING_FADE");
    return v && std::strcmp(v, "off") == 0;
  }();
  if (!dealer_copy_draw_ && known && !fade_off) {
    if (part == Part::kBottomLine && OwnBottomLine({e.x0, e.x1, e.y0, e.y1})) loading_line_seen_ = true;
    if (part == Part::kFull) loading_full_seen_ = true;
  }
  // The darkening over the picture (a black full-screen panel, partly transparent, after the
  // picture in the frame): the gradient's strips are drawn after it, as copies with more black.
  if (part == Part::kFull && flat && !dealer_copy_draw_ && (dealer_keys_ & kLoadingPicture) &&
      loading_options_.gradient_width > 0.0f && loading_options_.gradient_strength > 0.0f) {
    auto c2 = [&](uint32_t i) {
      return input.regs->Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4 + i);
    };
    if (c2(0) == 0.0f && c2(1) == 0.0f && c2(2) == 0.0f && c2(3) > 0.0f && c2(3) < 1.0f) {
      loading_overlay_.Keep(input);
      // At the darkening's own depth, which its test (greater) would refuse: greater or equal,
      // without depth writes - so the strips darken only where the darkening is the nearest
      // thing (the picture), not the lines, photo and spinner in front of it.
      RegisterFile& regs = *loading_overlay_.regs;
      auto depth = regs.Get<reg::RB_DEPTHCONTROL>();
      if (depth.zfunc == xenos::CompareFunction::kGreater) {
        depth.zfunc = xenos::CompareFunction::kGreaterEqual;
      } else if (depth.zfunc == xenos::CompareFunction::kLess) {
        depth.zfunc = xenos::CompareFunction::kLessEqual;
      }
      depth.z_write_enable = 0;
      regs[XE_GPU_REG_RB_DEPTHCONTROL] = depth.value;
      loading_strips_pending_ = true;
    }
  }
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu %016llX: x %.1f..%.1f y %.1f..%.1f -> loading %s (s %.3f t %.1f)%s\n",
                 input.index, static_cast<unsigned long long>(hud.hash), e.x0, e.x1, e.y0, e.y1,
                 PartName(part), p.s, p.t, loading_strips_pending_ && !dealer_copy_draw_ ? " (then the gradient)" : "");
  }
  return out;
}

}  // namespace renderer::exec
