// The dealership screens wide: recognising CAR SELECT, MY CARS
// and the manufacturer select by their own pictures, and
// placing each of their HUD draws in a wide frame. The layout's
// maths is exec\dealership_layout.h, has the screens' draws.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fmt/format.h>
#include <xxhash.h>

#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>

#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

namespace renderer::exec {

using namespace rex::graphics;

namespace {

// The screens' key textures (fetch constant 0 of a textured HUD quad), by size, format and the
// XXH3 of their base level's bytes (`fpk texture` prints it). The tile background and the garage
// photo: F10 frames 11549, 12164, 12324, 12369, 13362 (CAR SELECT, MY CARS), and in no other of the
// 93 captures together (the photo alone: MY PROFILE 2656, 2763, 4555; the tile alone: UPGRADE 3941,
// 7971). The manufacturer gradient (UI4\BuyCar\Manu_Select_BG): hashed from its .xds data in
// Media\UI\Textures.zip (no capture of that screen).
// The race loading screen's background picture (loading.cpp): the red "4", 1280x720 DXT1,
// the same on every page (dumps of frames 6400 and 6800 of a Quick Race's loading).
// A picture that changes with what the screen shows (a track's, a series') is known by its size
// alone (`any_hash`); its caller checks where it is drawn.
struct DealerKeyTexture {
  uint32_t width, height;
  xenos::TextureFormat format;
  uint64_t hash;
  uint32_t bit;
  bool any_hash = false;
};
constexpr uint32_t kTile = 1, kBackdrop = 2, kSpan = 4;  // Executor::kDealerTile ...
constexpr uint32_t kLoadingPicture = 8;                  // Executor::kLoadingPicture
// Executor::kDealerTrackPicture, kEventPicture, kEventCell, kVinylGrid.
constexpr uint32_t kTrackPicture = 32, kEventPicture = 64, kEventCell = 128, kVinylGrid = 256;
// Executor::kLobbyColumn.
constexpr uint32_t kLobbyColumn = 4096;
constexpr DealerKeyTexture kKeys[] = {
    // the car strip's tile background
    {8, 123, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x0BD68DDF9207716Full, kTile},
    // UI4\BuyCar\THUMBNAIL_BACKGROUND, the garage
    {1165, 314, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x0D5FE3DF9D5073E3ull, kBackdrop},
    // UI4\BuyCar\Manu_Select_BG
    {440, 313, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x329579D3F1051560ull, kSpan},
    // the race loading screen's background
    {1280, 720, xenos::TextureFormat::k_DXT1_AS_16_16_16_16, 0x622C6CC5168207A1ull, kLoadingPicture},
    // ENVIRONMENT SELECT's track picture (F10 7971 draw 114; in no other of the 80 captures)
    {881, 315, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0, kTrackPicture, true},
    // QUICK UPGRADE's class picture over the view, the same kind of key (F10 13891 draws
    // 172 and 385, two pictures at once; checked against every capture in out\logs, the check's
    // set, the baseline and 's dumps)
    {880, 313, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0, kTrackPicture, true},
    // SELECT EVENT's series picture and the two pictures of its event
    // grid's cells (draws 324, 687, 689; in no other of the 80 captures)
    {922, 617, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0, kEventPicture, true},
    {33, 43, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0xE993FDA104AA87ACull, kEventCell},
    {46, 36, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0xA59542D4E308AC40ull, kEventCell},
    // CREATE VINYL GROUP's canvas grid: one 200x200 cell, tiled 14 x 8 over
    // the screen (dump 10900, draw 71; in no other of the 80 captures)
    {200, 200, xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x7D83B83C6BB4D0E1ull, kVinylGrid},
    // SPLIT-SCREEN LOBBY's menu column (also under the ASSISTS & DIFFICULTY
    // page in 5617). The pause menu, My Profile and VIEW PHOTOS draw it
    // too: a key only with the lobby's own panels (Executor::kLobbyShape).
    {247, 720, xenos::TextureFormat::k_DXT4_5_AS_16_16_16_16, 0x769C33566310F057ull, kLobbyColumn},
};

}  // namespace

void KeptDraw::Keep(const DrawInput& from) {
  if (!regs) regs = std::make_unique<RegisterFile>();
  std::memcpy(regs->values, from.regs->values, sizeof(regs->values));
  memory.assign(from.memory, from.memory + (from.memory ? from.memory_count : 0));
  input = from;
  input.regs = regs.get();
  input.memory = memory.data();
}

uint32_t Executor::DealershipKey(const DrawInput& input) {
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  const uint32_t width = fetch.size_2d.width + 1, height = fetch.size_2d.height + 1;
  const DealerKeyTexture* candidate = nullptr;
  for (const DealerKeyTexture& key : kKeys) {
    if (key.width == width && key.height == height && key.format == fetch.format) candidate = &key;
  }
  if (!candidate) return 0;
  if (candidate->any_hash) return candidate->bit;
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* bytes = FindBytes(input, ir::MemoryKind::kTextureBase, 0, &ref);
  if (!ref || !bytes || !ref->length) return 0;
  const auto cache_key = std::make_pair(ref->address, ref->version);
  if (auto it = dealer_key_cache_.find(cache_key); it != dealer_key_cache_.end()) return it->second;
  const uint64_t hash = XXH3_64bits(bytes, ref->length);
  const uint32_t bit = hash == candidate->hash ? candidate->bit : 0;
  if (dealer_key_cache_.size() > 1024) dealer_key_cache_.clear();
  dealer_key_cache_[cache_key] = bit;
  if (!bit) {
    REXLOG_DEBUG("[hud] a {}x{} texture at {:08X} is not the dealership's (xxh3 {:016X})", width,
                 height, ref->address, hash);
  }
  return bit;
}

// The game's toasts' pictures (hud.h ToastBox): UI4\Common\Toast_Gradient (173x35, the
// badge pop-up's shine; the badge toast test aid's frames, draw 1600 of 7770, and the .xds in
// Media\UI\Textures.zip hash alike) and UI4\Common\Icon_Message (20x12, the saving message's icon;
// hashed from its .xds, no capture of it shown).
bool Executor::ToastKey(const DrawInput& input) {
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  const uint32_t width = fetch.size_2d.width + 1, height = fetch.size_2d.height + 1;
  if (fetch.format != xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16) return false;
  uint64_t want = 0;
  if (width == 173 && height == 35) want = 0x1F0C7425C9ED57FFull;
  if (width == 20 && height == 12) want = 0xD1373EAD7828E480ull;
  if (!want) return false;
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* bytes = FindBytes(input, ir::MemoryKind::kTextureBase, 0, &ref);
  if (!ref || !bytes || !ref->length) return false;
  const auto cache_key = std::make_pair(ref->address, ref->version);
  if (auto it = toast_key_cache_.find(cache_key); it != toast_key_cache_.end()) return it->second;
  const bool match = XXH3_64bits(bytes, ref->length) == want;
  if (toast_key_cache_.size() > 256) toast_key_cache_.clear();
  toast_key_cache_[cache_key] = match;
  return match;
}

// Photo mode's focus reticle: the UI4 scene 516_i_effectsmode's
// FOCUS_RETICLE, the texture UI4\HUD\Photomode_Focus_Reticle - 90x90 DXT5 (k_DXT4_5_AS_16_16_16_16), its
// .xds base level xxh3 C2C5037380EB0B24. Asked only while photo mode's own full-screen view is on
// (g_photo_full_screen), where the game draws nothing else of its overlay; known by its size and format there,
// the hash logged once per texture address for the record. `exact` (g_photo_return, the overlay drawn around it):
// the texture's bytes must be the reticle's too.
bool Executor::PhotoReticle(const DrawInput& input, bool exact) {
  constexpr uint64_t kReticleXxh3 = 0xC2C5037380EB0B24ull;
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
  if (fetch.format != xenos::TextureFormat::k_DXT4_5_AS_16_16_16_16 || fetch.size_2d.width + 1 != 90 ||
      fetch.size_2d.height + 1 != 90) {
    return false;
  }
  static uint32_t logged_address = 0;
  const ir::MemoryRef* ref = nullptr;
  const uint8_t* bytes = FindBytes(input, ir::MemoryKind::kTextureBase, 0, &ref);
  if (exact) {
    if (!ref || !bytes || !ref->length) return false;
    const auto cache_key = std::make_pair(ref->address, ref->version);
    if (auto it = photo_reticle_cache_.find(cache_key); it != photo_reticle_cache_.end()) return it->second;
    const bool match = XXH3_64bits(bytes, ref->length) == kReticleXxh3;
    if (photo_reticle_cache_.size() > 64) photo_reticle_cache_.clear();
    photo_reticle_cache_[cache_key] = match;
    return match;
  }
  if (ref && bytes && ref->length && ref->address != logged_address) {
    logged_address = ref->address;
    REXLOG_INFO("[hud] photo mode's reticle left out: the texture at {:08X}, {} bytes, xxh3 {:016X}", ref->address,
                ref->length, XXH3_64bits(bytes, ref->length));
  }
  return true;
}

// The frame just drawn, for g_photo_return (hud.h): the first frame end after it is set closes a frame it may
// have joined midway; a whole frame after that without the reticle's draw means the frames drawn have reached
// the game's return to its overlay. kPhotoReturnFrames ends it whatever the frames hold.
void Executor::PhotoReturnFrame() {
  const bool reticle = photo_reticle_in_frame_;
  photo_reticle_in_frame_ = false;
  if (!g_photo_return.load(std::memory_order_relaxed)) {
    photo_return_frames_ = 0;
    return;
  }
  ++photo_return_frames_;
  if ((photo_return_frames_ > 1 && !reticle) || photo_return_frames_ > kPhotoReturnFrames) {
    if (photo_return_frames_ > kPhotoReturnFrames) {
      REXLOG_INFO("[hud] photo mode's reticle still drawn {} frames after the HUD's return: shown again",
                  kPhotoReturnFrames);
    }
    g_photo_return.store(false, std::memory_order_relaxed);
    photo_return_frames_ = 0;
  }
}

bool Executor::ToastPart(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                         const draw_util::Scissor& scissor) {
  if (hud.placement == HudPlacement::kViewport || hud.placement == HudPlacement::kCentred ||
      hud.placement == HudPlacement::kSnapshot) {
    return false;
  }
  HudExtent ex{};
  if (!HudDrawExtent(input, vs, hud.placement, scissor, &ex, false)) return false;
  const HudRect e{ex.x0, ex.x1, ex.y0, ex.y1};
  // A tiling band draws the whole layer again, the screen's parts first: the toast's begin afresh.
  int32_t band = 0;
  if (input.regs->Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    band = input.regs->Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
  }
  if (band != toast_band_) {
    toast_band_ = band;
    toast_open_ = false;
  }
  const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (hud.texcoords_c20 && ToastKey(input)) {
    // Its box: the smallest plain panel drawn before it that holds it, else the last frame's.
    const HudRect* box = nullptr;
    for (const HudRect& p : toast_panels_) {
      if (HudRectHolds(p, e) && (!box || (p.x1 - p.x0) * (p.y1 - p.y0) < (box->x1 - box->x0) * (box->y1 - box->y0))) {
        box = &p;
      }
    }
    if (!box && toast_last_ && HudRectHolds(toast_rect_last_, e)) box = &toast_rect_last_;
    if (!box) return false;
    toast_rect_ = *box;
    toast_now_ = true;
    toast_open_ = true;
    if (debug) {
      std::fprintf(stderr, "[hud] draw %zu: a toast's picture, its box x %.1f..%.1f y %.1f..%.1f\n",
                   input.index, box->x0, box->x1, box->y0, box->y1);
    }
    return true;
  }
  if (flat && e.x1 - e.x0 >= kHudBoxMin && e.y1 - e.y0 >= kHudBoxMin && e.x0 > 0.5f && e.x1 < 1279.5f &&
      toast_panels_.size() < 128) {
    toast_panels_.push_back(e);
  }
  const HudRect* r = toast_now_ ? &toast_rect_ : toast_last_ ? &toast_rect_last_ : nullptr;
  if (!r) return false;
  if (!toast_open_ && flat && (ToastBox(*r, e) || ToastFrameLine(*r, e))) toast_open_ = true;
  const bool part = toast_open_ && HudRectHolds(*r, e);
  if (part && debug) std::fprintf(stderr, "[hud] draw %zu: a toast's part, centred\n", input.index);
  return part;
}

void Executor::LogDealership() {
  dealer_logged_ = hud_dealer_;
  event_logged_ = hud_dealer_ && hud_event_;
  list_logged_ = hud_dealer_ && hud_list_;
  if (hud_dealer_) {
    const dealership::Frame f = dealership::FrameOf(hud_squeeze_);
    REXLOG_INFO("[hud] the dealership layout: wide (factor {:.3f}; the layout {:.0f} units wide{}{}{})",
                hud_squeeze_, f.block,
                f.left > 0.5f ? fmt::format(", centred with {:.0f} each side", f.left) : std::string(),
                hud_event_ ? "; SELECT EVENT's places" : "",
                hud_list_ ? "; the split-screen pages' places" : "");
  } else {
    REXLOG_INFO("[hud] the dealership layout ends (factor {:.3f}; menu scene {})", hud_squeeze_,
                hud_menu_scene_);
  }
}

Executor::DealerMap Executor::DealershipAnchor(const DrawInput& input, const DxbcShader& vs,
                                               const HudShader& hud,
                                               const draw_util::ViewportInfo& viewport,
                                               const draw_util::Scissor& scissor, Ratio raster_x) {
  using namespace dealership;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  const Frame f = FrameOf(hud_squeeze_);
  const float k = f.k;
  DealerMap out;
  // A tiling band of its own (the 2D layer is drawn once per 256-row band, moved up by the window
  // offset): a popup's darkening is drawn again in each, the popup rule ends with the band.
  {
    int32_t band = 0;
    if (input.regs->Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
      band = input.regs->Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset;
    }
    if (band != dealer_band_) {
      dealer_band_ = band;
      dealer_modal_ = false;
    }
  }
  // A copy of the label strip's quad (x 0-115) as the fill or one fade strip left of the 3D box
  // (DrawOrTestUnpatched), in the ground's colour: side 1 / 4 the fill of the ground's
  // stretched hole left / right of the box, side 2 / 3 strip dealer_fade_strip_ over the box's left
  // / right edge.
  if (dealer_fade_side_) {
    const float box0 = dealer_box_.x0 + dealer_ground_shift_;
    float u0, u1, r0, r1;
    if (dealer_fade_side_ == 1) {
      // The ground's stretched hole left of the box.
      u0 = f.left + kLabelStrip;
      u1 = std::round(box0 / k) * k;
      r0 = dealer_box_.y0;
      r1 = dealer_box_.y1;
    } else if (dealer_fade_side_ == 4) {
      // ... and right of it.
      u0 = std::round((dealer_box_.x1 + dealer_ground_shift_) / k) * k;
      u1 = (std::ceil(dealer_hole1_ / k) + 1.0f) * k;
      r0 = dealer_box_.y0;
      r1 = dealer_box_.y1;
    } else if (dealer_fade_side_ == 3) {
      // The right edge's fade, strip 0 at the box's right edge.
      const float box1 = dealer_box_.x1 + dealer_ground_shift_;
      const float g1 = std::round(box1 / k) - 2.0f * float(dealer_fade_strip_);
      u0 = (g1 - 2.0f) * k;
      u1 = g1 * k;
      r0 = dealer_box_.y0;
      r1 = dealer_box_.y1;
    } else {
      // Two guest pixels a strip, on the pixel grid (strips clipped to fractions of a pixel came
      // out uneven: banding).
      const float g0 = std::round(box0 / k) + 2.0f * float(dealer_fade_strip_);
      u0 = g0 * k;
      u1 = (g0 + 2.0f) * k;
      r0 = dealer_box_.y0;
      r1 = dealer_box_.y1;
    }
    DealerMap fill;
    // The quad one guest column wider than its clip on each side: the clip (whole guest columns,
    // each edge shared with the next strip) then decides alone which host columns a strip covers,
    // as the loading screen's strips do. A quad mapped exactly onto its columns rounded its edges
    // differently from the scissor at a scale that is not whole: a host column in every five
    // uncovered at 5/4 (stripes).
    const float q0 = u0 / k - 1.0f, q1 = std::max(u0, u1) / k + 1.0f;
    fill.map = HudMap{(q1 - q0) / kLabelStrip, q0};
    fill.clip0 = u0 / k;
    fill.clip1 = std::max(u0, u1) / k;
    fill.round_clip = true;
    fill.row0 = r0;
    fill.row1 = r1;
    return fill;
  }
  // Black over the sides beside a full-screen picture in a popup (photo mode's full-size
  // photo): the popup's darkening again, opaque, across the frame, clipped to one side.
  if (dealer_photo_side_) {
    DealerMap side;
    side.map = HudMap{f.width / 1280.0f / k, 0.0f};
    side.clip0 = dealer_photo_side_ == 1 ? 0.0f : dealer_photo_x1_ / k;
    side.clip1 = dealer_photo_side_ == 1 ? dealer_photo_x0_ / k : f.width / k;
    side.round_clip = true;
    return side;
  }
  const uint32_t key = hud.texcoords_c20 ? DealershipKey(input) : 0;
  HudExtent e{};
  const bool known = hud.placement != HudPlacement::kViewport &&
                     hud.placement != HudPlacement::kCentred &&
                     HudDrawExtent(input, vs, hud.placement, scissor, &e, false);
  const bool flat_draw = hud.full_width_stretches && !hud.texcoords_c20;
  // Narrower than the frame (a full-width viewport is Host(1280) wide at any scale); its edges in
  // guest pixels.
  const bool own_viewport = viewport.xy_extent[0] < raster_x.Host(1280);
  const float vp0 = float(viewport.xy_offset[0]) / raster_x.value();
  const float vp1 = float(viewport.xy_offset[0] + viewport.xy_extent[0]) / raster_x.value();
  Part part = Part::kView;
  float string_x0 = known ? e.x0 : 640.0f;
  if (own_viewport && std::abs(vp0 - kLabelStrip) <= 2.0f && vp1 >= 1270.0f) {
    // The car strip: a viewport of its own from the label strip to the right edge.
    part = Part::kStrip;
  } else if (known) {
    if (HudText(hud.placement)) {
      // A glyph continuing the last one's string (same constants, starting within a glyph's
      // height of its end) is placed as the string's first glyph (HudAnchor's rule);
      // a CJK string's glyphs of either font too (hud.h HudGlyphSameString).
      const std::array<float, 10> glyph = GlyphStringKey(*input.regs, hud.placement);
      const float height = std::max(e.y1 - e.y0, 4.0f);
      if (dealer_glyph_.valid &&
          HudGlyphSameString(dealer_glyph_.kind, dealer_glyph_.key, dealer_glyph_.y0, dealer_glyph_.y1,
                             hud.placement, glyph, e.y0, e.y1) &&
          e.x0 >= dealer_glyph_.x1 - 3.0f * height && e.x0 <= dealer_glyph_.x1 + height) {
        string_x0 = dealer_glyph_.string_x0;
      } else {
        dealer_glyph_.valid = true;
        dealer_glyph_.kind = hud.placement;
        dealer_glyph_.key = glyph;
        dealer_glyph_.string_x0 = e.x0;
      }
      dealer_glyph_.x1 = e.x1;
      dealer_glyph_.y0 = e.y0;
      dealer_glyph_.y1 = e.y1;
    }
    Extent box = {e.x0, e.x1, e.y0, e.y1};
    if (own_viewport) box.x0 = std::max(box.x0, vp0), box.x1 = std::min(box.x1, vp1);
    const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
    if (hud_list_) {
      // The split-screen pages: their own places; the ASSISTS & DIFFICULTY page over
      // the blurred lobby (after the popup's blurred copy in this band) has the options' ones.
      const ListGeometry& g = hud_list_lobby_ && !dealer_modal_ ? kLobbyGeometry : kOptionsGeometry;
      part = ClassifyListPage(box, flat, string_x0, g);
    } else {
      part = Classify(box, flat, key == kBackdrop, key == kSpan, string_x0, DealerGeometry());
    }
    // A popup (MY CARS' "SELECT AN ACTION"): a plain panel over the whole screen
    // darkens it, and what is drawn after it in its tiling band is the popup, laid out about the
    // screen's centre in 16:9 - kept together, centred in the block (else its rows went different
    // ways). The screens' fade-in on entry draws such a panel too, followed only by the label
    // strip's shadow (x 115-133): the popup rule takes nothing at the label strip or in the car
    // strip, and ends with the band (it did not: the next bands' screen was drawn centred, and the
    // shadow at x 335 - the player's seam on entry).
    if (hud_list_) {
      // The split-screen pages keep their own places in a popup (no popup rule below).
    } else if (flat && e.x0 <= 0.5f && e.x1 >= 1279.5f && e.x1 - e.x0 < 2000.0f && e.y0 <= 1.0f &&
               e.y1 >= 719.0f) {
      if (!dealer_modal_ && debug) std::fprintf(stderr, "[hud] draw %zu: a popup?\n", input.index);
      dealer_modal_ = true;
      // Kept for the black beside a full-screen picture drawn after it in this band (below).
      if (!dealer_copy_draw_) {
        dealer_dark_.Keep(input);
        dealer_dark_band_ = dealer_band_;
        dealer_dark_seen_ = true;
      }
    } else if (dealer_modal_ && (part == Part::kLeft || part == Part::kRight || part == Part::kView) &&
               e.x0 >= kLabelStrip + 30.0f) {
      part = Part::kView;
    }
    // MY CARS' stats panel (x 995-1295, y 152-482, drawn before the photo): the view is narrower
    // (Options).
    if (!hud_list_ && part == Part::kRight && e.x0 >= kRightGroup && e.x1 >= 1279.0f && e.y0 >= 100.0f &&
        e.y1 <= kViewBottom && e.y1 - e.y0 >= 200.0f) {
      dealer_panel_ = true;
    }
  }
  Placement p = Place(part, known ? Extent{e.x0, e.x1, e.y0, e.y1} : Extent{640, 640, 360, 360}, f,
                      dealer_options_, dealer_panel_ || dealer_panel_last_);
  // The strip's stretch past the right edge is for its flat frame, the dimming and the row's own
  // tile-background ground: a tile's picture whose quad runs past x 1279 (the upgrade shop's FM
  // logo) keeps its shape.
  if (part == Part::kStrip && hud.texcoords_c20 && key != kTile && p.s != 1.0f) {
    p.s = 1.0f;
    p.t = f.left;
  }
  // QUICK UPGRADE's tile background, one quad under all its tiles: stretched from the
  // strip's left edge.
  if (part == Part::kStrip && key == kTile && own_viewport && known && p.s != 1.0f && e.x0 < vp0) {
    p = StripGround({e.x0, e.x1, e.y0, e.y1}, vp0, f);
  }
  // A 3D box in the view (the upgrade shop's car; DealershipComposite placed it).
  // The label strip's flat quad (x 0-115, the screen's height, drawn before the ground) is kept: the
  // fill and the fade left of the box are drawn as copies of it.
  if (dealer_box_seen_ && !dealer_copy_draw_ && known && part == Part::kLeft && flat_draw &&
      e.x0 <= 0.5f && std::abs(e.x1 - kLabelStrip) <= 1.0f && e.y1 - e.y0 >= 700.0f) {
    dealer_edge_.Keep(input);
    dealer_edge_seen_ = true;
  }
  // The view's ground: a flat frame mesh across the screen down to the strip with a hole at the box
  // (x 115-1280, y 0-646; the upgrade shop's draw 553): moved with the box, unstretched, so its hole
  // sits on the box; then the fill and the fade (DrawOrTestUnpatched).
  if (dealer_ground_wanted_ && !dealer_copy_draw_ && known && part == Part::kBar && flat_draw &&
      e.y0 <= 1.0f && e.y1 - e.y0 >= 400.0f && e.x0 >= 100.0f && e.x0 <= 130.0f) {
    dealer_ground_wanted_ = false;
    // It stays stretched with the bars (moving it carried its own 1-pixel rule at x 115 into the
    // view); its stretched hole always holds the centred box. Its right edge, for the fill.
    dealer_hole1_ = p.s * dealer_box_.x1 + p.t;
    for (uint32_t i = 0; i < 4; ++i) {
      dealer_ground_colour_[i] = input.regs->Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4 + i);
    }
    dealer_ground_pending_ = dealer_edge_seen_;
  }
  // A split-screen page's plain panel over the screen: its ground (the lobby's) over
  // the block, as the screens' ground; a popup's darkening (the ASSISTS page's, after the blurred
  // copy of the lobby) over the whole frame, the sides too.
  // Wider than the block, the ground is drawn again in black over the sides (as the screens'
  // ground, dealer_black_): it hides there what it hides at 16:9 (the template's footer bars) and
  // leaves what is in front of it (the header band, by depth).
  if (hud_list_ && known && flat_draw && FullScreenPanel({e.x0, e.x1, e.y0, e.y1})) {
    const bool whole = dealer_modal_ || dealer_side_;
    p.s = (whole ? f.width : f.block) / std::max(e.x1 - e.x0, 1.0f);
    p.t = (whole ? 0.0f : f.left) - p.s * e.x0;
    p.clip0 = whole ? 0.0f : f.left;
    p.clip1 = whole ? f.width : f.left + f.block;
    if (dealer_side_) {
      p.clip0 = dealer_side_ == 1 ? 0.0f : f.left + f.block;
      p.clip1 = dealer_side_ == 1 ? f.left : f.width;
    } else if (!dealer_modal_ && !dealer_copy_draw_ && f.left > 0.5f) {
      dealer_black_.Keep(input);
      const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      std::memcpy(&dealer_black_.regs->values[XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4], black,
                  sizeof(black));
      dealer_sides_ = true;
    }
  }
  if (!hud_list_ && part == Part::kBar && dealer_modal_ && known && e.y0 <= 1.0f && e.y1 >= 719.0f) {
    // The popup's darkening: over the whole screen, the black sides too.
    p.s = f.width / std::max(e.x1 - e.x0, 1.0f);
    p.t = -p.s * e.x0;
    p.clip0 = 0.0f;
    p.clip1 = f.width;
    // A popup over a blurred copy of the screen (photo mode's VIEW PHOTOS): its
    // darkening leaves the selected photo's tile undarkened (a clear window in its mesh,
    // x 530-750), and stretched, the window went with it - a white sliver either side of
    // the centred photo. So it keeps its shape centred, the window on the photo, and is
    // drawn again over each side, stretched, clipped to the side (dealer_photo_side_).
    if (dealer_blur_seen_ && dealer_blur_band_ == dealer_band_ && !dealer_copy_draw_ &&
        dealer_dark_seen_ && dealer_dark_band_ == dealer_band_ && f.width > 1280.5f) {
      p.s = 1.0f;
      p.t = (f.width - 1280.0f) * 0.5f;
      dealer_photo_x0_ = p.t;
      dealer_photo_x1_ = p.t + 1280.0f;
      dealer_photo_sides_ = true;
      if (debug) {
        std::fprintf(stderr, "[hud] draw %zu: the darkening over a blurred screen, centred\n",
                     input.index);
      }
    }
  }
  // A picture over the whole screen in a popup (photo mode's VIEW PHOTOS, the
  // full-size photo: a 1280x720 quad): at 16:9 it fills the screen, so it keeps its
  // shape centred in the frame, black beside it (it went with the label strip's
  // left-hand group, the menu showing through on its right). The black: the popup's
  // darkening of this band again, opaque and without its depth test, over each side
  // (DrawOrTestUnpatched, dealer_photo_side_). Its zoom in from the thumbnail and back
  // out (CentredPicture: centred on x 640 at 16:9 in every frame) stays centred too;
  // from x0 < 145 on it had gone left. The black beside it once it fills the screen.
  const bool full_picture = known && FullScreenQuad({e.x0, e.x1, e.y0, e.y1});
  if (!hud_list_ && dealer_modal_ && known && hud.texcoords_c20 && !key && !dealer_copy_draw_ &&
      (full_picture || CentredPicture({e.x0, e.x1, e.y0, e.y1}))) {
    p.s = 1.0f;
    p.t = (f.width - 1280.0f) * 0.5f;
    p.clip0 = 0.0f;
    p.clip1 = f.width;
    if (full_picture && dealer_dark_seen_ && dealer_dark_band_ == dealer_band_ && p.t > 0.5f) {
      RegisterFile& regs = *dealer_dark_.regs;
      const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      std::memcpy(&regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4], black, sizeof(black));
      auto depth = regs.Get<reg::RB_DEPTHCONTROL>();
      depth.z_enable = 0;
      depth.z_write_enable = 0;
      depth.stencil_enable = 0;
      regs[XE_GPU_REG_RB_DEPTHCONTROL] = depth.value;
      dealer_photo_x0_ = p.t;
      dealer_photo_x1_ = p.t + 1280.0f;
      dealer_photo_sides_ = true;
    }
    if (debug) {
      std::fprintf(stderr, "[hud] draw %zu: a photo in a popup, centred%s\n",
                   input.index, dealer_photo_sides_ ? ", black beside it" : "");
    }
  }
  p.t += dealer_shift_;  // an empty tile: a copy of the last one, one or more pitches on
  out.map = HudMap{p.s / k, p.t / k};
  out.clip0 = p.clip0 / k;
  out.clip1 = p.clip1 / k;
  if (part == Part::kStrip) {
    // Its viewport ends at x 1279: widened to the frame, its scissor to the block's right edge.
    out.widen_viewport = true;
    out.clip0 = std::max(out.clip0, out.map.a * float(scissor.offset[0]) + out.map.b);
  }
  if (part == Part::kGround && dealer_side_) {
    // The ground again, in black, over one side of the block (dealer_black_).
    out.clip0 = dealer_side_ == 1 ? 0.0f : (f.left + f.block) / k;
    out.clip1 = dealer_side_ == 1 ? f.left / k : f.width / k;
    return out;
  }
  if (part == Part::kGround && !dealer_copy_draw_ && !dealer_options_.ground_to_edges &&
      f.left > 0.5f) {
    // Wider than the block, the ground kept in it: nothing else covers the sides (the guest
    // frame's memory there is stale), so the ground is drawn there again in black (its colour is
    // vertex constant c2) - after the bars and rules that run to the edges, behind them.
    dealer_black_.Keep(input);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(&dealer_black_.regs->values[XE_GPU_REG_SHADER_CONSTANT_000_X + 2 * 4], black,
                sizeof(black));
    dealer_sides_ = true;
  }
  // The empty tiles: rows of like draws in the strip. The nine tile backgrounds (slots 0-8) come
  // one after another after the strip's own background, not in slot order (frame 12369: 8, 7, 1,
  // 2, 3, 6, 4, 5, 0) and all alike (the focus is a brightening and a dimming drawn over them);
  // the lines between the tiles (x 335 ... 1215) before them. Each row goes on from its rightmost
  // one to the block's right edge.
  if (!dealer_copy_draw_) {
    const bool row_part = part == Part::kStrip && own_viewport && known &&
                          !HudText(hud.placement) &&
                          ((hud.full_width_stretches && !hud.texcoords_c20) || key == kTile);
    DealerRun& run = dealer_run_;
    const int32_t width = int32_t(std::lround(e.x1 - e.x0)), height = int32_t(std::lround(e.y1 - e.y0));
    const int32_t top = int32_t(std::lround(e.y0));
    if (row_part && run.count && run.shader == hud.hash && run.key == key && run.width == width &&
        run.height == height && run.top == top) {
      ++run.count;
      run.min_x0 = std::min(run.min_x0, e.x0);
    } else {
      EndDealerRun(f);
      if (row_part) {
        run.shader = hud.hash;
        run.key = key;
        run.width = width;
        run.height = height;
        run.top = top;
        run.count = 1;
        run.min_x0 = e.x0;
        run.max_x0 = e.x0 - 1.0f;
      }
    }
    if (row_part && e.x0 > run.max_x0) {
      // The rightmost so far: kept to be copied.
      run.max_x0 = e.x0;
      run.Keep(input);
    }
    // The manufacturer select's lines between the tiles (outside the strip's viewport):
    // the game's last one goes on to the block's right edge at the tiles' pitch.
    if (part == Part::kStrip && !own_viewport && known && flat_draw && !dealer_line_copies_) {
      const uint32_t copies = LineCopies(e.x0, dealer_strip_pitch_, f);
      if (copies) {
        dealer_line_.Keep(input);
        dealer_line_copies_ = copies;
        dealer_line_pitch_ = dealer_strip_pitch_;
      }
    }
    // QUICK UPGRADE's lines between its tiles, one after another: gathered, and the
    // rightmost copied on after the draw that ends them (EndDealerLineRun).
    const bool strip_line = part == Part::kStrip && !own_viewport && known && flat_draw;
    DealerRun& lines = dealer_lines_;
    if (strip_line && lines.count < kDealerLineRun) {
      if (!lines.count || e.x0 > lines.max_x0) {
        lines.max_x0 = e.x0;
        lines.Keep(input);
      }
      dealer_lines_x0_[lines.count++] = e.x0;
    } else if (!strip_line) {
      EndDealerLineRun(f);
    }
  }
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu %016llX: x %.1f..%.1f y %.1f..%.1f%s -> %s (s %.3f t %.1f, clip %.0f..%.0f)%s\n",
                 input.index, static_cast<unsigned long long>(hud.hash), e.x0, e.x1, e.y0, e.y1,
                 own_viewport ? " (own viewport)" : "", PartName(part), p.s, p.t, p.clip0, p.clip1,
                 dealer_copies_ && !dealer_copy_draw_          ? " (then the last row's copies)"
                 : dealer_line_copies_ && !dealer_copy_draw_ ? " (then the line's copies)"
                                                               : "");
  }
  return out;
}

Executor::DealerMap Executor::DealershipComposite() {
  // The scene's composite (a full-screen post draw) in a dealership frame
  // with a 3D view in a box (the UPGRADE / PAINT shop's car, a viewport x
  // 115-995): at its own size, so the car keeps its shape, clipped to the
  // box. Centred between the view's left edge and the stats panel, both
  // edges faded into the view's ground (DealershipAnchor).
  using namespace dealership;
  const Frame f = FrameOf(hud_squeeze_);
  const float view0 = f.left + kLabelStrip, view1 = f.left + f.block - kRightPanel;
  const float t = (view0 + view1) * 0.5f - (dealer_box_.x0 + dealer_box_.x1) * 0.5f;
  DealerMap out;
  out.map = HudMap{1.0f / f.k, t / f.k};
  // Only the box: outside it the composite holds the scene target's grey.
  out.clip0 = std::max((f.left + kLabelStrip) / f.k, (dealer_box_.x0 + t) / f.k);
  out.clip1 = std::min((f.left + f.block) / f.k, (dealer_box_.x1 + t) / f.k);
  // The view's ground (a frame mesh with a hole at the box, drawn after this) stays stretched with
  // the bars; its stretched hole beside the box is filled in the ground's colour and the box's
  // edges are faded into it (covering the box's edge texels, the scene target's grey).
  dealer_ground_shift_ = t;
  dealer_ground_clip0_ = (f.left + kLabelStrip) / f.k;
  dealer_ground_clip1_ = (f.left + f.block) / f.k;
  dealer_ground_wanted_ = true;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug) {
    std::fprintf(stderr, "[hud] the scene's composite: box x %.0f..%.0f y %.0f..%.0f -> t %.1f\n",
                 dealer_box_.x0, dealer_box_.x1, dealer_box_.y0, dealer_box_.y1, t);
  }
  return out;
}

void Executor::EndDealerRun(const dealership::Frame& frame) {
  DealerRun& run = dealer_run_;
  const uint32_t count = run.count;
  run.count = 0;
  // At least four alike, evenly a tile's pitch apart (the tiles 220 wide, the lines between them).
  if (count < 4 || dealer_copies_) return;
  const float pitch = (run.max_x0 - run.min_x0) / float(count - 1);
  if (pitch < 150.0f || pitch > 300.0f) return;
  dealer_strip_pitch_ = pitch;  // for the manufacturer select's lines (LineCopies)
  const uint32_t copies = dealership::ExtraTiles(run.max_x0, pitch, frame);
  if (!copies) return;
  std::swap(dealer_copy_, dealer_run_);
  dealer_run_.count = 0;
  dealer_copies_ = copies;
  dealer_pitch_ = pitch;
}

void Executor::EndDealerLineRun(const dealership::Frame& frame) {
  DealerRun& lines = dealer_lines_;
  const uint32_t count = lines.count;
  lines.count = 0;
  // A row of tiles this frame gave the pitch already (the manufacturer select's lines, LineCopies).
  if (dealer_strip_pitch_ > 0.0f || dealer_line_copies_) return;
  const float pitch = dealership::LineRunPitch(dealer_lines_x0_, count);
  if (!(pitch > 0.0f)) return;
  const uint32_t copies = dealership::LineCopies(lines.max_x0, pitch, frame);
  if (!copies) return;
  std::swap(dealer_line_, dealer_lines_);
  dealer_lines_.count = 0;
  dealer_line_copies_ = copies;
  dealer_line_pitch_ = pitch;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug) {
    std::fprintf(stderr, "[hud] %u strip lines at a pitch of %.2f: the last (x %.1f) copied %u times\n",
                 count, pitch, dealer_line_.max_x0, copies);
  }
}

}  // namespace renderer::exec
