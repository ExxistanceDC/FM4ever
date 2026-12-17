#include "exec/wide_art.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <rex/logging.h>
#include <xxhash.h>

#include "gfx/device.h"
#include "gfx/command_list.h"

namespace renderer::exec {

namespace {
std::atomic<uint32_t (*)()> g_pad_style_source{nullptr};
std::atomic<int (*)()> g_keyboard_picture_source{nullptr};
}  // namespace

void SetPadStyleSource(uint32_t (*source)()) { g_pad_style_source = source; }

uint32_t PadStyle() {
  uint32_t (*source)() = g_pad_style_source.load(std::memory_order_relaxed);
  return source ? source() : 0;
}

void SetKeyboardPictureSource(int (*source)()) { g_keyboard_picture_source = source; }

int KeyboardPicture() {
  int (*source)() = g_keyboard_picture_source.load(std::memory_order_relaxed);
  return source ? source() : -1;
}

namespace {
// The last frames' anchors by publish serial (a frame is published at its swap, then handed to the presenter), and
// the serial of the frame handed over last: the prompt is drawn with the anchor of the image the window shows.
constexpr uint64_t kAnchorRing = 8;
struct AnchorSlot {
  uint64_t serial = 0;
  bool set = false;
  PromptAnchor anchor;
  bool spinner_set = false;
  SpinnerAnchor spinner;
};
std::mutex g_anchor_mutex;
AnchorSlot g_anchors[kAnchorRing];  // under g_anchor_mutex
uint64_t g_published = 0, g_presented = 0;
}  // namespace

void PublishPromptAnchor(const PromptAnchor* anchor, const SpinnerAnchor* spinner) {
  std::lock_guard lock(g_anchor_mutex);
  AnchorSlot& slot = g_anchors[++g_published % kAnchorRing];
  slot.serial = g_published;
  slot.set = anchor != nullptr;
  if (anchor) slot.anchor = *anchor;
  slot.spinner_set = spinner != nullptr;
  if (spinner) slot.spinner = *spinner;
  // The storage screen's spinner coming and going (when the screen the percentage covers is up).
  static bool shown = false;
  if ((spinner != nullptr) != shown) {
    shown = spinner != nullptr;
    REXLOG_INFO("[hud] the storage screen's spinner {} (frame {})", shown ? "shows" : "is gone", g_published);
  }
}

bool LastSpinnerAnchor(SpinnerAnchor* anchor) {
  std::lock_guard lock(g_anchor_mutex);
  const uint64_t serial = g_presented ? g_presented : g_published;
  const AnchorSlot& slot = g_anchors[serial % kAnchorRing];
  if (slot.serial != serial || !slot.spinner_set) return false;
  *anchor = slot.spinner;
  return true;
}

void NotePromptFramePresented() {
  std::lock_guard lock(g_anchor_mutex);
  g_presented = g_published;
}

bool LastPromptAnchor(PromptAnchor* anchor, uint64_t* newer) {
  std::lock_guard lock(g_anchor_mutex);
  // The presented frame's (the latest published before any frame was handed over: offline tools, no presenter).
  const uint64_t serial = g_presented ? g_presented : g_published;
  if (newer) *newer = g_published - serial;
  const AnchorSlot& slot = g_anchors[serial % kAnchorRing];
  if (slot.serial != serial || !slot.set) return false;
  *anchor = slot.anchor;
  return true;
}

namespace {
// The latest replacement of each image, by name (ReplaceWideArtImage), and a counter of them.
struct Replacement {
  uint32_t width = 0, height = 0;
  std::shared_ptr<const std::vector<uint8_t>> rgba;
};
std::mutex g_replace_mutex;
std::map<std::string, Replacement> g_replacements;  // under g_replace_mutex
std::atomic<uint64_t> g_replace_generation{0};
}  // namespace

void ReplaceWideArtImage(const std::string& name, uint32_t width, uint32_t height, std::vector<uint8_t> rgba) {
  if (!width || !height || rgba.size() != size_t(width) * height * 4) return;
  {
    std::lock_guard lock(g_replace_mutex);
    g_replacements[name] = {width, height, std::make_shared<const std::vector<uint8_t>>(std::move(rgba))};
  }
  g_replace_generation.fetch_add(1, std::memory_order_acq_rel);
}

void WideArt::ApplyPending() {
  const uint64_t generation = g_replace_generation.load(std::memory_order_acquire);
  if (generation == applied_generation_) return;
  std::map<std::string, Replacement> replacements;
  {
    std::lock_guard lock(g_replace_mutex);
    replacements = g_replacements;
  }
  applied_generation_ = generation;
  size_t applied = 0;
  for (size_t i = 0; i < images_.size(); ++i) {
    const auto it = replacements.find(images_[i].name);
    if (it == replacements.end() || applied_pixels_[i] == it->second.rgba.get()) continue;
    WideArtImage& image = images_[i];
    image.image_width = it->second.width;
    image.image_height = it->second.height;
    image.rgba = *it->second.rgba;
    applied_pixels_[i] = it->second.rgba.get();
    ++applied;
    // Every crop of the old pixels given up: released with the next submission, the shader tables made with them
    // not reused (as for a crop given up for a new width).
    for (auto c = crops_.lower_bound({int(i), 0u}); c != crops_.end() && c->first.first == int(i);) {
      for (const auto& [key, handle] : c->second.views) free_views_.push_back(handle);
      if (c->second.texture) retired_.push_back(std::move(c->second.texture));
      views_reused_ = true;
      c = crops_.erase(c);
    }
  }
  if (applied) REXLOG_INFO("[wide art] {} picture(s) replaced while running", applied);
}

WideArt::WideArt(gfx::Device& device, std::vector<WideArtImage> images)
    : device_(device), images_(std::move(images)) {
  applied_pixels_.assign(images_.size(), nullptr);
  ApplyPending();
  style_variants_.resize(images_.size());
  for (const WideArtImage& image : images_) {
    has_layout_pictures_ = has_layout_pictures_ || (image.layout >= 0 && image.quad_aspect > 0.0f);
  }
  for (size_t i = 0; i < images_.size(); ++i) {
    if (images_[i].style < 0) continue;
    for (size_t j = 0; j < images_.size(); ++j) {
      const WideArtImage& a = images_[i];
      const WideArtImage& b = images_[j];
      if (b.style < 0 || a.width != b.width || a.height != b.height || a.format != b.format ||
          a.hash != b.hash) {
        continue;
      }
      if (style_variants_[i].size() <= size_t(b.style)) style_variants_[i].resize(size_t(b.style) + 1, -1);
      style_variants_[i][size_t(b.style)] = int(j);
    }
  }
  // One view per picture drawn in a session (a few per controller style, more with the keyboard's sets).
  heap_ = device_.CreateDescriptorHeap(gfx::DescriptorHeapType::kViews, 256, false);
  if (heap_) {
    heap_start_ = device_.CpuStart(heap_.get());
    heap_size_ = 256;
    descriptor_size_ = device_.DescriptorSize(gfx::DescriptorHeapType::kViews);
  }
  size_t styled = 0;
  for (const WideArtImage& image : images_) {
    if (image.style >= 0) {
      ++styled;  // the controller prompts and pictures: one summary line below
      continue;
    }
    REXLOG_INFO("[wide art] {}: {}x{} for the {}x{} original (format {}, xxh3 {:016X})", image.name,
                image.image_width, image.image_height, image.width, image.height,
                uint32_t(image.format), image.hash);
  }
  if (styled) REXLOG_INFO("[wide art] {} controller prompt and picture images", styled);
}

int WideArt::ForStyle(int found) const {
  if (found < 0 || images_[size_t(found)].style < 0) return found;
  const std::vector<int>& variants = style_variants_[size_t(found)];
  const uint32_t style = PadStyle();
  return style < variants.size() ? variants[style] : -1;
}

bool WideArt::HasShaped(int index) const {
  if (index < 0 || size_t(index) >= images_.size()) return false;
  const WideArtImage& a = images_[size_t(index)];
  for (const WideArtImage& b : images_) {
    if (b.quad_aspect > 0.0f && b.hash == a.hash && b.width == a.width && b.height == a.height &&
        b.format == a.format) {
      return true;
    }
  }
  return false;
}

int WideArt::Shaped(int index, float aspect) const {
  if (index < 0 || size_t(index) >= images_.size()) return index;
  const WideArtImage& a = images_[size_t(index)];
  const int unshaped = a.quad_aspect > 0.0f ? -1 : index;
  bool shape = false, layouts = false;
  int layout = -2;  // asked once, only for an original with layout pictures
  for (size_t j = 0; j < images_.size(); ++j) {
    const WideArtImage& b = images_[j];
    if (b.quad_aspect <= 0.0f || b.hash != a.hash || b.width != a.width || b.height != a.height ||
        b.format != a.format) {
      continue;
    }
    if (b.layout >= 0) {
      layouts = true;
      if (layout == -2) layout = KeyboardPicture();
    }
    if (aspect > 0.0f && std::abs(aspect / b.quad_aspect - 1.0f) < 0.01f) {
      if (b.layout < 0 || b.layout == layout) return int(j);
      shape = true;
    }
  }
  // A layout picture's original while its page is up: never itself (the KEYBOARD + MOUSE page's icon).
  if (shape || (layouts && unshaped < 0 && layout >= 0)) return kHideDraw;
  return unshaped;
}

int WideArt::LayoutPicture(float aspect, float width) const {
  if (!has_layout_pictures_ || aspect <= 0.0f || width <= 0.0f) return -1;
  const int layout = KeyboardPicture();
  if (layout < 0) return -1;
  for (size_t j = 0; j < images_.size(); ++j) {
    const WideArtImage& b = images_[j];
    if (b.layout == layout && b.quad_aspect > 0.0f && b.quad_width > 0.0f &&
        std::abs(aspect / b.quad_aspect - 1.0f) < 0.01f && std::abs(width / b.quad_width - 1.0f) < 0.03f) {
      return int(j);
    }
  }
  return -1;
}

bool WideArt::Candidate(uint32_t width, uint32_t height,
                        rex::graphics::xenos::TextureFormat format) const {
  for (const WideArtImage& image : images_) {
    if (image.width == width && image.height == height && image.format == format) return true;
  }
  return false;
}

bool WideArt::TitleCandidate(uint32_t width, uint32_t height,
                             rex::graphics::xenos::TextureFormat format) const {
  for (const WideArtImage& image : images_) {
    if (image.kind == WideArtKind::kTitlePanel && image.width == width && image.height == height &&
        image.format == format) {
      return true;
    }
  }
  return false;
}

int WideArt::Match(uint32_t width, uint32_t height, rex::graphics::xenos::TextureFormat format,
                   const ir::MemoryRef& ref, const uint8_t* bytes, uint64_t* original_hash) {
  if (original_hash) *original_hash = 0;
  if (!Candidate(width, height, format) || !bytes || !ref.length) return -1;
  const auto key = std::make_pair(ref.address, ref.version);
  if (auto it = matches_.find(key); it != matches_.end()) {
    if (original_hash && it->second >= 0) *original_hash = images_[size_t(it->second)].hash;
    return ForStyle(it->second);
  }
  const uint64_t hash = XXH3_64bits(bytes, ref.length);
  int found = -1;
  for (size_t i = 0; i < images_.size() && found < 0; ++i) {
    const WideArtImage& image = images_[i];
    if (image.width == width && image.height == height && image.format == format &&
        image.hash == hash && image.quad_aspect <= 0.0f) {
      found = int(i);
    }
  }
  // An original only shaped images replace (the KEYBOARD + MOUSE page's microphone icon): the first, for
  // Shaped to pick by the quad's shape (the original itself drawn on any other).
  for (size_t i = 0; i < images_.size() && found < 0; ++i) {
    const WideArtImage& image = images_[i];
    if (image.width == width && image.height == height && image.format == format && image.hash == hash) {
      found = int(i);
    }
  }
  if (matches_.size() > 4096) matches_.clear();
  matches_[key] = found;
  if (original_hash && found >= 0) *original_hash = images_[size_t(found)].hash;
  const bool title_size = TitleCandidate(width, height, format);
  if (found >= 0 && images_[size_t(found)].style >= 0) {
    REXLOG_DEBUG("[wide art] {}: the original found at {:08X}", images_[size_t(found)].name,
                 ref.address);
  } else if (found >= 0) {
    REXLOG_INFO("[wide art] {}: the original found at {:08X}", images_[size_t(found)].name, ref.address);
  } else if (title_size) {
    // Another of the title's slide-show photos (it has six slots): kept, placed in the wide 4.
    REXLOG_INFO("[wide art] a {}x{} texture at {:08X} with no wide version (xxh3 {:016X}): a title "
                "slide without one?", width, height, ref.address, hash);
  } else {
    // A texture of an original's size and format with other bytes: another picture, or the
    // original loaded differently (then its hash in the table is stale).
    REXLOG_DEBUG("[wide art] a {}x{} texture at {:08X} is no original (xxh3 {:016X})", width, height,
                 ref.address, hash);
  }
  return ForStyle(found);
}

gfx::CpuDescriptor WideArt::Srv(int index, float aspect, gfx::Format format, uint32_t mapping) {
  if (index < 0 || size_t(index) >= images_.size() || !heap_) return {};
  ApplyPending();
  // The images are 8-bit RGBA; views of other formats would read them differently. A replacement
  // of a block-compressed original (DXT1 / DXT4-5: the pad pictures and their callout lines)
  // decodes to R, G, B, A as the image holds them: viewed as 8-bit RGBA with its mapping.
  const bool block_compressed = format == gfx::Format::kBC1Unorm || format == gfx::Format::kBC2Unorm ||
                                format == gfx::Format::kBC3Unorm;
  if (block_compressed && images_[size_t(index)].kind == WideArtKind::kReplacement) {
    format = gfx::Format::kR8G8B8A8Unorm;
  }
  if (format != gfx::Format::kR8G8B8A8Unorm) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_WARN("[wide art] {}: the original is viewed as DXGI format {}, not 8-bit RGBA; kept",
                  images_[size_t(index)].name, uint32_t(format));
    }
    return {};
  }
  const WideArtImage& image = images_[size_t(index)];
  const uint32_t crop =
      image.kind == WideArtKind::kTitlePanel || image.kind == WideArtKind::kReplacement
          ? image.image_width
          : std::clamp(uint32_t(float(image.image_height) * aspect + 0.5f), 1u, image.image_width);
  if (!crops_.count({index, crop})) RetireOldestCrop(index);
  Crop& entry = crops_[{index, crop}];
  entry.last_use = ++use_serial_;
  if (!entry.texture) {
    // The centred crop, uploaded once.
    const uint32_t x0 = (image.image_width - crop) / 2;
    gfx::TextureDesc desc;
    desc.width = crop;
    desc.height = image.image_height;
    desc.format = gfx::Format::kR8G8B8A8Unorm;
    gfx::Ref<gfx::Resource> texture = device_.CreateTexture(desc, gfx::ResourceState::kCopyDest);
    if (!texture) {
      crops_.erase({index, crop});
      return {};
    }
    gfx::SubresourceFootprint footprint;
    const uint64_t total = device_.CopyableFootprints(desc, 0, 1, 0, &footprint);
    const gfx::Ref<gfx::Resource> upload =
        device_.CreateBuffer({total, gfx::HeapType::kUpload, false, gfx::ResourceState::kGenericRead});
    uint8_t* mapped = upload ? device_.Map(upload.get(), false) : nullptr;
    if (!mapped) {
      crops_.erase({index, crop});
      return {};
    }
    for (uint32_t y = 0; y < image.image_height; ++y) {
      std::memcpy(mapped + footprint.offset + size_t(y) * footprint.footprint.row_pitch,
                  image.rgba.data() + (size_t(y) * image.image_width + x0) * 4, size_t(crop) * 4);
    }
    device_.Unmap(upload.get());
    const bool copied = device_.SubmitAndWait([&](gfx::CommandSink& list) {
      gfx::TextureCopyLocation dst, src;
      dst.resource = texture.get();
      src.resource = upload.get();
      src.type = gfx::TextureCopyLocation::Type::kPlacedFootprint;
      src.offset = footprint.offset;
      src.footprint = footprint.footprint;
      list.CopyTextureRegion(dst, 0, 0, 0, src, nullptr);
      const gfx::Barrier barrier = gfx::Barrier::Transition(
          texture.get(), gfx::ResourceState::kCopyDest, gfx::ResourceState::kAllShaderResource);
      list.ResourceBarrier(1, &barrier);
    });
    if (!copied) {
      crops_.erase({index, crop});
      return {};
    }
    entry.texture = texture;
    REXLOG_INFO("[wide art] {}: {}x{} of the image in use (aspect {:.3f})", image.name, crop,
                image.image_height, aspect);
  }
  const auto view_key = std::make_pair(format, mapping);
  if (auto it = entry.views.find(view_key); it != entry.views.end()) return it->second;
  gfx::CpuDescriptor handle;
  if (!free_views_.empty()) {
    handle = free_views_.back();
    free_views_.pop_back();
    views_reused_ = true;
  } else {
    if (heap_used_ >= heap_size_) return {};
    handle = {heap_start_.ptr + uint64_t(heap_used_++) * descriptor_size_};
  }
  // As the translated shaders declare 2D textures (Textures: 2D arrays of one).
  gfx::ViewDesc view;
  view.format = format;
  view.dimension = gfx::ViewDimension::kTexture2DArray;
  view.mapping = mapping | gfx::kMappingAlwaysSet;
  view.mip_levels = 1;
  view.slices = 1;
  device_.CreateShaderResourceView(entry.texture.get(), &view, handle);
  entry.views[view_key] = handle;
  return handle;
}

void WideArt::RetireOldestCrop(int index) {
  auto first = crops_.lower_bound({index, 0u});
  size_t count = 0;
  auto oldest = crops_.end();
  for (auto it = first; it != crops_.end() && it->first.first == index; ++it) {
    ++count;
    if (oldest == crops_.end() || it->second.last_use < oldest->second.last_use) oldest = it;
  }
  if (count < kCropsPerImage || oldest == crops_.end()) return;
  for (const auto& [key, handle] : oldest->second.views) free_views_.push_back(handle);
  if (oldest->second.texture) retired_.push_back(std::move(oldest->second.texture));
  crops_.erase(oldest);
}

bool WideArt::TakeRetired(std::vector<gfx::Ref<gfx::Resource>>* out) {
  const bool any = views_reused_ || !retired_.empty();
  for (gfx::Ref<gfx::Resource>& texture : retired_) out->push_back(std::move(texture));
  retired_.clear();
  views_reused_ = false;
  return any;
}
}  // namespace renderer::exec
