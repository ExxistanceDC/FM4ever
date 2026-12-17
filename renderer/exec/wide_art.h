// Wide art: wider versions of full-screen pictures the game draws at 16:9. In a frame
// presented wider than 16:9, a full-screen picture is otherwise stretched over the width (or the
// screen kept at 16:9 for it); with a wide version the executor binds that instead, cropped to the
// frame's shape around its centre, so one image drawn at the widest aspect (32:9) serves every
// display. A 16:9 frame keeps the original.
//
// An original is known by its texture's size and format and an XXH3 hash of its base level's
// recorded bytes (`fpk texture <dump> <draw> <slot> <out>` prints it). The images come as 8-bit
// RGBA in the original texture's channel order (as `fpk texture` writes it): the replacement is
// viewed with the original binding's format and component mapping, so it samples as the original
// would.
//
// The title screen's car panels are wide art of another kind: not full-screen pictures
// but four 649x720 quads at the right of the frame (the black "4" and three photos shown through
// it), each replaced whole by a wider image that continues the original to the right at the same
// scale. Where the Executor puts them is its title layout (Executor::TitlePanelMap).
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <rex/graphics/xenos.h>

#include "gfx/device.h"
#include "gfx/ref.h"
#include "gfx/types.h"
#include "ir/frame_packet.h"

namespace renderer::exec {


enum class WideArtKind {
  // A full-screen picture: the wide image is cropped around its centre to the frame's shape.
  kFullScreen,
  // One of the title screen's car panels: the whole wide image, its left edge and its height the
  // original's, its scale the original's (so it reaches image_width * height / image_height of the
  // original's texels to the right of the original's left edge).
  kTitlePanel,
  // A plain replacement (the title's logo): a picture of the original's proportions
  // (any scale) drawn instead of it wherever the original is drawn as a HUD quad, at every aspect
  // ratio, 16:9 included.
  kReplacement,
};

// The controller style the prompts and pad pictures follow: a replacement with a style
// is drawn only while the source says that style; several images (one per style) may replace the
// same original, and with none for the style in use the original is drawn. The source is any-thread
// and cheap (an atomic); unset = style 0 (the game's own Xbox prompts).
void SetPadStyleSource(uint32_t (*source)());
uint32_t PadStyle();

// The keyboard picture a page shows (the KEYBOARD + MOUSE page's, by its KEYBOARD LAYOUT row): a shaped
// image with a layout (WideArtImage::layout) is drawn only while the source says that layout; -1 (or no source):
// none. Any-thread and cheap.
void SetKeyboardPictureSource(int (*source)());
int KeyboardPicture();

// The help bar's A button as the last finished frame drew it (fm4 app\options_prompt.cpp draws the mode
// select's OPTIONS prompt beside it): the quad of the game's A icon, or of the keyboard's long key the bar draws
// in its place, after the frame's layout (so it follows the bar on a wide screen), in the presented frame - x 0 at its
// left edge to 1 at its right, y 0 at the top to 1 at the bottom. With several, the lowest (the bar's). The executor
// publishes it once per frame, the app reads it; any thread.
struct PromptAnchor {
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  float frame_aspect = 16.0f / 9.0f;  // the frame's shape (width / height) as it is presented
  bool long_key = false;              // the keyboard's long key (its quad stretched to the key's word)
  // The frame's left part as its layout moves it (FM4ever's version at the bar's left end, under the
  // logo): a guest x (16:9 units) of the screen's left third shows at left_a x + left_b of the presented frame's
  // 1280 across (the title layout's left third on a wide screen; as drawn at 16:9 and below).
  float left_a = 1.0f, left_b = 0.0f;
  // The options pages' table (fm4 app\gameplay_credit.h centres GAMEPLAY's credit line between them), in the
  // same units as x0 / x1: the left end of the rule under the column headers and the divider between the table and
  // the description panel, as the frame's layout put them; both 0 when the frame has no such table.
  float table_left = 0.0f, table_right = 0.0f;
};
inline constexpr uint64_t kPromptAHash = 0x95644C0B2202BE17ull;        // UI4\A_Button_F3, 32x32
inline constexpr uint64_t kPromptLongKeyHash = 0xCEEA45332AAEB6F4ull;  // UI4\Common\E3_Arrow (prompt_keys.cpp)
// The storage screen's spinner ring ("Saving content...", fm4 app\rerate_percent.cpp draws the one-off
// re-rate's percentage in its middle): the extent of the draw of its eight segments after the frame's
// layout, in the presented frame's 0-1 as PromptAnchor's. Its texture: 128x128 8_8_8_8_AS_16_16_16_16,
// XXH3 of the base level kSpinnerHash (the 405 capture's draw 28: a quad list of 8 quads, 32 vertices).
struct SpinnerAnchor {
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  float frame_aspect = 16.0f / 9.0f;
};
inline constexpr uint64_t kSpinnerHash = 0xF51A19A5FC93BCD7ull;
// Both of the frame at once (null: none in that frame).
void PublishPromptAnchor(const PromptAnchor* anchor, const SpinnerAnchor* spinner = nullptr);
// The live renderer hands the frame published last to the presenter (its GetSwapSource): LastPromptAnchor gives that
// frame's anchor from then on, not a newer frame's still on its way to the window (the prompt kept with the image
// under it while the bar slides in).
void NotePromptFramePresented();
// `newer`: how many frames have been published since that one (on their way to the window).
bool LastPromptAnchor(PromptAnchor* anchor, uint64_t* newer = nullptr);
// The spinner of that same frame.
bool LastSpinnerAnchor(SpinnerAnchor* anchor);

// A picture replaced while the game runs (the keyboard's prompts follow the key bindings; the
// probe): the image named `name` (WideArtImage::name) gets these
// pixels (8-bit, in the original's channel order, as the image held them) and this size. Any thread. Every WideArt
// takes the latest replacement of each name at its next Srv, and at its construction (an executor made later, after
// a resolution-scale change, gets it too); the image is uploaded again on its next draw. A name no image has is kept
// for one made later.
void ReplaceWideArtImage(const std::string& name, uint32_t width, uint32_t height, std::vector<uint8_t> rgba);

struct WideArtImage {
  std::string name;
  WideArtKind kind = WideArtKind::kFullScreen;
  // A replacement's controller style (PadStyle), or -1: drawn whatever the style.
  int style = -1;
  // Drawn stretched to its own shape (a keyboard's long key with its word, any width): its quad's
  // height and left edge kept, the quad made as wide as the picture is. The game's help bars make the room
  // for it (fm4 game\prompt_keys.cpp).
  bool stretch = false;
  // Drawn only on a quad of this shape (its width over its height, within 1%), whatever the style, in place of the
  // style's image of the same original (the HOW TO PLAY page's keyboard, whose quad the game's scene is
  // widened to per layout, fm4 game\howto_keyboard.cpp); 0 = by style as above.
  float quad_aspect = 0.0f;
  // With quad_aspect: drawn only while KeyboardPicture() says this layout, -1 = always (the KEYBOARD +
  // MOUSE page's keyboard, both layouts on one quad shape, the original the page's hidden lobby talk icon). A quad of
  // the shape with no image for the layout in force is not drawn at all.
  int layout = -1;
  // With layout: the quad's width in 16:9 guest pixels (the 1280x720 frame's units). While its page is up, a HUD quad
  // of this shape and width (3%) is drawn as the picture whatever its texture (WideArt::LayoutPicture).
  float quad_width = 0.0f;
  // The title screen's map background (also the mode select's): a wide frame that draws it keeps
  // the next frame in the title layout when that has no 3D scene (Executor).
  bool title_background = false;
  // The original guest texture.
  uint32_t width = 0, height = 0;
  rex::graphics::xenos::TextureFormat format{};
  uint64_t hash = 0;
  // The wide image: image_width x image_height x 4 bytes.
  uint32_t image_width = 0, image_height = 0;
  std::vector<uint8_t> rgba;
};

class WideArt {
 public:
  WideArt(gfx::Device& device, std::vector<WideArtImage> images);

  // Which image a texture is the original of (-1: none). A texture of an original's size and
  // format is hashed once per memory version. For an original with per-style replacements, the
  // image of the style in use now (-1 when that style has none). An original that only shaped images replace
  // (WideArtImage::quad_aspect) gives the first of them, for Shaped. `original_hash`: the original's hash when the
  // texture is one, whatever the style in use (0 when it is none).
  int Match(uint32_t width, uint32_t height, rex::graphics::xenos::TextureFormat format,
            const ir::MemoryRef& ref, const uint8_t* bytes, uint64_t* original_hash = nullptr);
  // Whether a texture of this size and format may be an original (Match would hash it).
  bool Candidate(uint32_t width, uint32_t height, rex::graphics::xenos::TextureFormat format) const;
  // ... of a title panel (WideArtKind::kTitlePanel).
  bool TitleCandidate(uint32_t width, uint32_t height,
                      rex::graphics::xenos::TextureFormat format) const;

  // A view (non-shader-visible) of image `index` cropped around its centre to `aspect` (width /
  // height; the whole image when it is narrower, and always for a title panel or a replacement), in `format` with
  // component `mapping`. ptr 0 when the format is not 8-bit RGBA or creating it failed - except for
  // a replacement of a block-compressed original (the pad pictures), viewed as 8-bit RGBA
  // with the original's mapping (its texels decode to R, G, B, A).
  gfx::CpuDescriptor Srv(int index, float aspect, gfx::Format format, uint32_t mapping);
  // The crops given up since the last call (an image keeps kCropsPerImage, the least recently used
  // goes for a new width: a window being resized): their textures, which the GPU may still read,
  // appended to `out` for the caller to release with its next submission. True when any were
  // given up or a given-up view's place was taken again since the last call: a view taken before
  // may now show another crop.
  bool TakeRetired(std::vector<gfx::Ref<gfx::Resource>>* out);

  // Whether image index is drawn stretched to its shape (WideArtImage::stretch), and that shape: its
  // picture's width over its height.
  bool stretch(int index) const { return images_[size_t(index)].stretch; }
  // Whether the original image `index` replaces has images drawn by their quad's shape (WideArtImage::quad_aspect),
  // and the one for a quad of shape `aspect` (width / height): that image; kHideDraw when the quad has that shape
  // but no image of it is to be shown now (WideArtImage::layout); else `index`, or -1 (the original) when `index`
  // is itself a shaped image (an original only shaped images replace, Match).
  // While a layout picture's page is up (KeyboardPicture() >= 0), an original that only shaped images replace is
  // never drawn as itself: kHideDraw on a quad of no picture's shape too.
  static constexpr int kHideDraw = -2;
  bool HasShaped(int index) const;
  int Shaped(int index, float aspect) const;
  // The layout picture for a HUD quad of shape `aspect` (width / height) and `width` (16:9 guest pixels) while its
  // page is up, whatever the quad's texture (WideArtImage::quad_width): its index, else -1. Whether there are any.
  int LayoutPicture(float aspect, float width) const;
  bool HasLayoutPictures() const { return has_layout_pictures_; }
  float ImageAspect(int index) const {
    const WideArtImage& image = images_[size_t(index)];
    return image.image_height ? float(image.image_width) / float(image.image_height) : 1.0f;
  }

  const std::string& name(int index) const { return images_[size_t(index)].name; }
  WideArtKind kind(int index) const { return images_[size_t(index)].kind; }
  bool title_background(int index) const { return images_[size_t(index)].title_background; }
  // A title panel's reach: its image's width over the original's at the original's scale (1 when
  // it is no wider; the image spans that many times the original's width from its left edge).
  float Reach(int index) const {
    const WideArtImage& image = images_[size_t(index)];
    return float(image.image_width) * float(image.height) /
           (float(image.image_height) * float(image.width));
  }
  // The largest Reach of the title panels (0 without any).
  float TitleReach() const {
    float reach = 0.0f;
    for (size_t i = 0; i < images_.size(); ++i) {
      if (images_[i].kind == WideArtKind::kTitlePanel) reach = std::max(reach, Reach(int(i)));
    }
    return reach;
  }

 private:
  struct Crop {
    gfx::Ref<gfx::Resource> texture;
    std::map<std::pair<gfx::Format, uint32_t>, gfx::CpuDescriptor> views;
    uint64_t last_use = 0;
  };
  static constexpr size_t kCropsPerImage = 3;
  // Gives up image `index`'s least recently used crop when it has kCropsPerImage.
  void RetireOldestCrop(int index);

  // The image of the style in use for the original image `found` matched (styled replacements).
  int ForStyle(int found) const;
  // The replacements made since the last call (ReplaceWideArtImage) taken in: the pixels copied, the image's crops
  // given up through the retire path.
  void ApplyPending();
  uint64_t applied_generation_ = 0;
  std::vector<const void*> applied_pixels_;  // per image: the replacement in it (null: its own pixels)

  gfx::Device& device_;
  std::vector<WideArtImage> images_;
  bool has_layout_pictures_ = false;
  // Per image with a style: every image of the same original, by style (-1 none).
  std::vector<std::vector<int>> style_variants_;
  // (address, version) -> image or -1.
  std::map<std::pair<uint32_t, uint64_t>, int> matches_;
  // (image, crop width) -> texture and its views: up to kCropsPerImage of an image.
  std::map<std::pair<int, uint32_t>, Crop> crops_;
  uint64_t use_serial_ = 0;
  std::vector<gfx::Ref<gfx::Resource>> retired_;
  bool views_reused_ = false;
  gfx::Ref<gfx::DescriptorHeap> heap_;
  gfx::CpuDescriptor heap_start_;
  uint32_t heap_used_ = 0, heap_size_ = 0, descriptor_size_ = 0;
  std::vector<gfx::CpuDescriptor> free_views_;  // places of given-up crops' views
};

}  // namespace renderer::exec
