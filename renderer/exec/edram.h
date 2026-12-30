// Edram: the executor's model of the Xbox 360's 10 MB EDRAM. Draws render into host render
// targets (one per EDRAM base, storage format, sample count and pitch); FM4 reinterprets EDRAM
// across formats and MSAA modes (clears a 1x surface with a 4x pass, reads color as depth, keeps
// data between frames), so every 5 KB tile has an owner, and when a render target needs tiles
// another one owns, the owner dumps them into an EDRAM buffer in the guest's exact layout and the
// new one loads them (shaders\edram_dump.hlsl, edram_load.hlsl). Resolves and resolve clears run
// on the EDRAM buffer with the SDK's precompiled resolve shaders (Xenia's semantics: formats,
// sample selection, exponent bias, endianness, tiling) - or, when one render target still holds
// every tile a resolve reads, straight from it with FM4ever's port of those shaders
// (shaders\edram_resolve.hlsl), its tiles staying its own; a resolve clear covering whole tiles
// is noted, not written.
//
// The approach follows the SDK's render target cache (BSD-3, Xenia-derived: tile ownership,
// the EDRAM layout of its dumps, pipeline\render_target\cache.cpp and
// d3d12\render_target_cache.cpp), with transfers through the EDRAM buffer instead of direct
// host-to-host copies.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <rex/graphics/util/draw.h>

#include "exec/scale.h"
#include "exec/scaled_resolves.h"
#include "exec/textures.h"
#include "gfx/command_list.h"
#include "gfx/device.h"

namespace renderer::exec {

class Edram {
 public:
  // At a resolution scale the EDRAM buffer holds (80 * N) x (16 * N) samples per tile (the SDK's
  // scaled layout, N = scale.layout_x/y()) and render targets rasterize at scale.raster_x/y()
  // pixels per guest pixel.
  Edram(gfx::Device& device, ResolutionScale scale) : device_(device), scale_(scale) {}
  ~Edram();
  bool Initialize();
  const ResolutionScale& scale() const { return scale_; }
  // Where scaled resolves keep their output (required at a scale; the executor's).
  void set_scaled_resolves(ScaledResolves* scaled) { scaled_resolves_ = scaled; }

  using ViewAllocator = Textures::ViewAllocator;

  struct RenderTarget {
    bool depth = false;
    uint32_t base = 0;          // EDRAM tile
    uint32_t format = 0;        // storage color format / depth format
    uint32_t samples_log2 = 0;  // 0, 1 (2x), 2 (4x)
    uint32_t pitch_tiles = 0;   // tiles per row in this surface's layout (64bpp: 2 per 80 samples)
    bool is_64bpp = false;
    Ratio raster_x = Ratio(1), raster_y = Ratio(1);  // host pixels per guest pixel
    // Guest pixels: the tile row's width; the rows its resource holds - grown to the rows draws
    // reach, at most max_height, every row the EDRAM can hold from the base.
    uint32_t width = 0, height = 0, max_height = 0;
    uint32_t host_width = 0, host_height = 0;  // pixels of the host resource (raster Host(width))
    uint32_t index = 0;
    // At ownership epoch bound_epoch, the tiles [base, + bound_length) - those in the tile columns
    // [bound_columns[0], [1]) - were owned by this render target and marked stale in the EDRAM
    // buffer (BindForDraw skips them while that holds).
    uint64_t bound_epoch = 0;
    uint32_t bound_length = 0, bound_columns[2] = {};
    gfx::Ref<gfx::Resource> resource;  // typeless
    gfx::ResourceState state = gfx::ResourceState::kCommon;
    gfx::Format draw_format = gfx::Format::kUnknown;  // render target / depth view format for drawing
    gfx::Format uint_format = gfx::Format::kUnknown;  // color: UINT view for dumps and loads
    gfx::CpuDescriptor draw_view{};                   // render target or depth stencil view
    gfx::CpuDescriptor load_view{};  // color: UINT render target view (depth loads use draw_view)
    bool cleared = false;  // depth: once, with its sample positions (BindForDraw)
    // Its tiles in rows [constant_rows[0], [1]) and columns [constant_columns[0], [1]) hold
    // constant_value in every sample, as an EDRAM dword (a clear rectangle drew them,
    // Overwrite::constant_values; nothing drew on it since): their dump is that value noted for the
    // EDRAM buffer, written there only when something reads it there.
    uint32_t constant_rows[2] = {}, constant_columns[2] = {}, constant_value = 0;
    bool Constant(uint32_t relative_tile) const {
      const uint32_t row = relative_tile / pitch_tiles, column = relative_tile % pitch_tiles;
      return row >= constant_rows[0] && row < constant_rows[1] && column >= constant_columns[0] &&
             column < constant_columns[1];
    }
    bool AnyConstant() const { return constant_rows[1] > constant_rows[0]; }
    // ReleaseIdle: when it was last looked up (Edram::set_seconds), and whether its
    // resource was let go (made again, with its views in the same places, when next needed).
    uint32_t last_used = 0;
    bool released = false;
    // One-pass scene (SetOversized): a target drawn taller than the EDRAM holds it -
    // only its first tracked_tiles are in the model's tiles, the rest are its own, never dumped or
    // loaded (its resolves read it directly, its resolve clears are host clears).
    bool oversized = false;
    uint32_t tracked_tiles = 0;
    // Its own rows' contents, per tile row from its base: the serial (Edram::own_serial_) of
    // the write it holds of that row of its own-rows group (OwnRowsGroup); 0 none. Sized at its first use.
    std::vector<uint64_t> own_serials;
    // A resolve clear of all of it not yet done on its resource (ClearOversized):
    // done by Settle before anything reads or partly draws it, left out where a draw writes
    // everything first (BindForDraw's overwrite).
    bool pending_clear = false;
    uint32_t pending_top = 0;  // host rows [pending_top, host_height) still pending (Settle's reach)
    float pending_color[4] = {};
    float pending_depth = 0.0f;
    uint8_t pending_stencil = 0;
  };

  // A render target as a draw uses it: guest format (not yet the storage format), pixel pitch, and
  // the raster scale it is drawn at, per axis (0: the resolution scale's; a surface drawn at two
  // rasters is two render targets, whose tiles go through the EDRAM buffer like any other's).
  struct Binding {
    bool depth = false;
    uint32_t base = 0, format = 0, samples_log2 = 0, pitch_pixels = 0;
    Ratio raster_x = Ratio(0), raster_y = Ratio(0);
    // False: the draw only tests against it (a depth buffer without depth or stencil writes) - its
    // tiles are made current in it, but what the EDRAM buffer holds of them stays current too
    // (the scene's 4x depth was dumped again for its second resolve after draws
    // that only test it).
    bool writes = true;
  };
  // What a rectangle draws (Executor::RectDraw): nothing outside the guest pixel
  // columns [reach_x0, reach_x1), and every sample of the guest pixels [x0, x1) x [y0, y1) of every
  // bound surface, every channel, whatever was there (the XDK's clears; empty: none). Bindings with
  // bit i of constant_mask get the same EDRAM dword, constant_values[i], in every one of those.
  struct Overwrite {
    uint32_t reach_x0 = 0, reach_x1 = 0;
    uint32_t reach_y0 = 0, reach_y1 = 0;  // and the rows it reaches at all (SyncOwnRows)
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t constant_mask = 0;
    uint32_t constant_values[5] = {};
  };
  // The EDRAM dword a render target of storage format `format` dumps for a sample a draw wrote
  // `color` into (the host's conversion to its format, then edram.hlsli's PackColor), or depth
  // `depth` (the host depth value) and `stencil` (PackDepth). False where the conversions are not
  // exact - rounding the host and the dump could do differently - or the format is not handled.
  static bool PackConstantColor(const float color[4], uint32_t format, uint32_t* dword);
  static bool PackConstantDepth(float depth, uint32_t stencil, uint32_t format, uint32_t* dword);
  // Makes render targets current for a draw writing rows [0, rows) of each surface: creates them
  // and transfers the tiles of that footprint which another render target or the EDRAM buffer
  // holds. out[i] is null if a render target cannot be created. With `overwrite`, only the tile
  // columns it reaches are made current, and the whole tiles it writes everything in become the
  // render targets' without being loaded.
  bool BindForDraw(gfx::CommandList* list, ViewAllocator allocate, void* context,
                   const Binding* bindings, size_t count, uint32_t rows, RenderTarget** out,
                   const Overwrite* overwrite = nullptr);

  // The render target of a binding (made if new; null if it cannot be), holding at least its rows
  // [0, rows) (grown on `list` if not: what it holds is kept).
  RenderTarget* Target(const Binding& binding, gfx::CommandList* list = nullptr, uint32_t rows = 0) {
    RenderTarget* rt = GetRenderTarget(binding, rows);
    if (rt && list) Settle(list, *rt);
    return rt && Fit(list, nullptr, nullptr, *rt, rows) ? rt : nullptr;
  }
  // Does a resolve clear still pending on rt's resource (RenderTarget::pending_clear) - its pending
  // rows above host row `reach` (the rows the work that follows can touch; the rest stay pending),
  // but `covered` (host pixels a draw recorded next writes in every sample, channel, depth and
  // stencil bit). Call before reading or drawing on rt's resource outside the model.
  void Settle(gfx::CommandList* list, RenderTarget& rt, const gfx::Rect* covered = nullptr,
              uint32_t reach = UINT32_MAX);
  // `rt` becomes the owner of the tiles of its rows [0, rows) without loading them: the caller
  // writes every pixel of them before anything reads them (the scene FSR upscaled into a render
  // target at the resolution scale).
  void TakeOver(RenderTarget& rt, uint32_t rows);

  // A resolve: brings the source tiles into the EDRAM buffer, copies them to the shared memory
  // (UNORDERED_ACCESS afterwards) and performs the resolve's clears on the EDRAM buffer.
  // `host`: a texture that samples the destination, written too when the copy
  // goes direct and is a 32bpp one (*host_written then true).
  // `repeat_ok`: nothing outside the model wrote the shared memory, the host
  // texture or a render target since the previous resolve (the caller's test: the packet before this
  // one was that resolve) - a copy identical to that one, from a source unchanged since, then writes
  // the same bytes where they already are and is left out.
  bool Resolve(gfx::CommandList* list, ViewAllocator allocate, void* context,
               const rex::graphics::draw_util::ResolveInfo& info, gfx::Resource* shared_memory,
               gfx::ResourceState& shared_memory_state, const Textures::HostTexture* host = nullptr,
               bool* host_written = nullptr, bool repeat_ok = false);
  // The next resolve's destination base's texel on the texture it starts (RB_COPY_DEST_BASE plus
  // whole 32x32 macro tiles: Executor::ResolveDestOrigin), x | y << 16: at a rational scale the
  // destination's blocks are counted from the texture's origin.
  void set_resolve_dest_origin(uint32_t origin) { resolve_dest_origin_ = origin; }

  // The render target at a base with a storage format and sample count, if any (debugging; not a
  // released one).
  RenderTarget* Find(bool depth, uint32_t base, uint32_t format, uint32_t samples_log2);
  // Render targets are made once and kept; their resources are let go when unused.
  // The time a lookup marks a render target used at (the executor's seconds).
  void set_seconds(uint32_t seconds) { seconds_ = seconds; }
  // Lets go of the resources of render targets not looked up for more than `max_age` seconds that
  // own no EDRAM tile (what they held is in the EDRAM buffer or another target: they would load
  // it again anyway) and are not in `keep` - into `releases`, for the caller to free once the GPU
  // is done with them. A later lookup makes the resource again. Returns the bytes let go.
  uint64_t ReleaseIdle(uint32_t max_age, const std::vector<const RenderTarget*>& keep,
                       std::vector<gfx::Ref<gfx::Resource>>* releases);
  // Where a render target's resource replaced by a larger one goes, for the caller to free once
  // the GPU is done with it (the executor's releases; unset: kept until the model goes).
  void set_releases(std::vector<gfx::Ref<gfx::Resource>>* releases) { releases_ = releases; }
  // The list the model's calls are recorded into (CreateResource waits for its worker).
  void set_list(gfx::CommandList* list) { list_ = list; }

  // Guest 2x MSAA samples at the positions the Xenos reference renders them (ROV path: samples 0
  // and 3 of the standard 4x pattern, top-left and bottom-right) instead of the host 2x pattern;
  // other sample counts use the standard positions. Set before 2x rendering and before 2x depth
  // buffers are read (depth decompression uses the current positions). A new command list starts
  // with the standard positions: call ResetSamplePositions.
  void SetSamplePositions(gfx::CommandList* list, uint32_t samples_log2);
  void ResetSamplePositions() { xenos_2x_positions_ = false; }

  // Test aid (fpk edramtest): fills the EDRAM buffer from `pattern` (a buffer of buffer_bytes()),
  // loads the first `rows` rows of a render target from it, overwrites the whole buffer with 0xCD
  // bytes, dumps the render target's tiles back and copies the buffer into `readback`. Returns
  // how many tiles (from binding.base) went through the render target, 0 on failure.
  uint32_t DebugRoundTrip(gfx::CommandList* list, ViewAllocator allocate, void* context,
                          const Binding& binding, uint32_t rows, gfx::Resource* pattern,
                          gfx::Resource* readback);
  uint32_t buffer_bytes() const { return edram_bytes_; }
  struct Stats {
    uint32_t render_targets = 0, dumps = 0, loads = 0, dumped_tiles = 0, loaded_tiles = 0,
             resolve_copies = 0, resolve_clamps = 0, resolve_clears = 0, load_pipeline_failures = 0,
             load_pipelines_built_on_draw = 0;  // not ready from the prebuild when first needed
    uint64_t overwritten_tiles = 0;  // taken over without a load (BindForDraw's overwritten_rows)
    // Loads of tiles a resolve clear left uniform done as host clears, and their tiles; tiles a
    // resolve clear covered whole that were not dumped before it.
    uint64_t uniform_loads = 0, uniform_tiles = 0, clear_dumps_skipped = 0;
    // Dumps of constant render targets noted instead (RenderTarget::Constant), and the tiles
    // that had to be written into the EDRAM buffer after all.
    uint64_t constant_dump_tiles = 0, materialized_tiles = 0;
    // Render targets made again taller: in all, those whose contents were copied, and
    // those whose contents went to the EDRAM buffer first.
    uint32_t grown = 0, grown_copied = 0, grown_dumped = 0;
    // Resolve copies read from the render target holding their tiles (no dump first), and
    // the tiles that were not dumped for them; resolve clears of whole tiles only noted
    // (their value written into the EDRAM buffer only when something reads it there).
    uint64_t direct_resolves = 0, direct_tiles = 0, noted_clears = 0;
    // Direct resolves made by a specialised variant.
    uint64_t specialised_resolves = 0;
    // One-pass scene: resolves over an oversized target that could not read it directly (Resolve).
    uint64_t oversized_mismatches = 0;
    // One-pass scene: own rows copied between targets sharing them (SyncOwnRows), and their tiles.
    uint64_t own_row_handovers = 0, own_row_tiles = 0;
    // Resolve clears of oversized targets left pending, and of those: done whole,
    // done around a draw that writes the rest, and left out entirely.
    uint64_t pending_clears = 0, pending_settled = 0, pending_partial = 0, pending_dropped = 0;
    // Resolve copies left out as repeats of the one before (Resolve's repeat_ok).
    uint64_t repeated_copies = 0;
    // Loads done in parts (LoadRows), and the tiles of them cleared instead of loaded.
    uint64_t split_loads = 0, split_cleared_tiles = 0;
    // Loads taken straight from the render target holding their tiles (DirectHandover), and their tiles.
    uint64_t direct_handovers = 0, direct_handover_tiles = 0;
    // A rational scale: copies from the EDRAM buffer (edram_resolve.hlsl
    // BUFFER_SOURCE) and clears (edram_fill.hlsl clear); tiles whose rows of unused slots were filled
    // for a reader of another row layout (PrepareRows).
    uint64_t buffer_resolves = 0, fraction_clears = 0, sparse_filled_tiles = 0;
  };
  const Stats& stats() const { return stats_; }
  // The render targets' video memory (their resources' allocation sizes), in bytes.
  uint64_t RenderTargetBytes() const {
    uint64_t bytes = 0;
    for (const auto& rt : render_targets_) {
      if (rt && rt->resource) bytes += device_.TextureBytes(device_.TextureDescOf(rt->resource.get()));
    }
    return bytes;
  }
  bool stencil_reference_output() const { return stencil_reference_output_; }
  // The one-pass scene (game\scene_tiling.cpp; the default, off with
  // fm4_xbox360_scene_bands): the game's MSAA
  // scene drawn as one tile, its 1280x720 colour and depth taller than the EDRAM - each a target of its
  // own past the tiles the model tracks. Off: as the Xbox 360 (a target's footprint is capped where
  // the next one starts, nothing drawn past it). Any thread. fpk sets it from the capture's ir::SceneMode (one
  // pass when the capture has none); FM4_DEBUG_SCENE_ONE_PASS=1 / =0 overrides either way.
  static void SetOversized(bool on);
  static bool Oversized();
  // Raised whenever the model records work that sets a pipeline or graphics state of its own
  // (tile dumps and loads, resolves): the executor's record of what its list has bound for draws
  // is stale then (Executor::BoundState).
  uint64_t state_epoch() const { return state_epoch_; }
  // Changes whenever a tile's owner changes (BindForDraw's loads, resolves, take-overs).
  uint64_t ownership_epoch() const { return ownership_epoch_; }
  // Test aid: every transfer, resolve copy and clear printed to stdout while set (fpk).
  void set_trace(bool on) { trace_ = on; }
  bool trace() const { return trace_; }

 private:
  bool trace_ = false;
  static constexpr uint32_t kTileCount = 2048;
  static constexpr int32_t kOwnerEdram = -1;

  // `rows`: the guest rows a new render target's resource is made for (Fit grows it later).
  RenderTarget* GetRenderTarget(const Binding& binding, uint32_t rows);
  RenderTarget* GetRenderTargetSlow(const Binding& binding, uint32_t rows);
  // The render target's resource and views (`first`: its view slots taken now; else the same
  // slots again, after ReleaseIdle or Fit, once the calls recorded with the old views are replayed).
  // False if it cannot be made.
  bool CreateResource(RenderTarget& rt, bool first);
  // Render targets hold only the rows draws reach: every row the EDRAM can hold from
  // a base, at the resolution scale, made a target of a 32x32 thumbnail 240x16383 pixels and the
  // livery editor's 60 targets 7.4 GB at 4K. The rows a resource is made with for draws reaching
  // `rows`: whole steps of kFitRows, at most max_height (all of it with FM4_DEBUG_RT_FULL_HEIGHT).
  static constexpr uint32_t kFitRows = 64;
  uint32_t FitHeight(const RenderTarget& rt, uint32_t rows) const;
  // Makes rt's resource hold rows [0, rows) (at most max_height): a taller resource in place of
  // the old one, with the same views. When the target owns EDRAM tiles (its contents are the
  // newest), a single-sampled colour target's are copied into the new resource on `list`; a depth
  // or multisampled one's are dumped into the EDRAM buffer (allocate / context: the dumps' views),
  // which then owns them, and loaded again by the next draw. False if the resource cannot be made.
  bool Fit(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt, uint32_t rows);
  bool full_height_ = false;  // FM4_DEBUG_RT_FULL_HEIGHT=1: every target as earlier
  uint32_t grow_stress_ = 0, grow_stress_count_ = 0;  // FM4_DEBUG_RT_GROW_STRESS (BindForDraw)
  std::vector<gfx::Ref<gfx::Resource>>* releases_ = nullptr;
  gfx::CommandList* list_ = nullptr;
  std::vector<gfx::Ref<gfx::Resource>> retired_;  // no releases_: kept until the model goes
  uint32_t seconds_ = 0;
  // Makes the EDRAM buffer hold the latest data of [start, start + count) (absolute tiles).
  void MakeEdramCurrent(gfx::CommandList* list, ViewAllocator allocate, void* context,
                        uint32_t start, uint32_t count);
  // `run_length` (nonzero): the tiles are rows of that many, a pitch apart (tile_count of them).
  void Dump(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
            uint32_t first_tile, uint32_t tile_count, uint32_t run_length = 0);
  // MakeEdramCurrent for `rows` rows of `row_length` tiles from `base`, `pitch` apart (a resolve's
  // span): one dump when a single render target holds them all at that pitch, else a batch of
  // dumps with one barrier after them (a resolve dumped row by row, a barrier each).
  void MakeSpanCurrent(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                       uint32_t row_length, uint32_t rows, uint32_t pitch);
  bool dump_batch_ = false, uav_pending_ = false;
  // `run_length` (nonzero): the tiles are rows of that many, a pitch apart (tile_count of them).
  void Load(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
            uint32_t first_tile, uint32_t tile_count, uint32_t run_length = 0);
  // A load of tiles, where the ones that all hold one 32-bit value in the EDRAM buffer (a resolve
  // clear's, uniform_) are a host clear of their pixels with the texel the load would write - the
  // same bits without the load's passes (a depth load is 9 where the host has no stencil reference
  // output).
  void LoadRange(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                 uint32_t first_tile, uint32_t tile_count);
  // LoadRange of a range where some whole rows hold one value and others not (the
  // final 1x target: 528 of its 720 tiles a resolve clear's zero): those rows cleared on the host, the
  // rest loaded - their value not written into the EDRAM buffer and loaded back. False (nothing done)
  // if the range is not that. FM4_DEBUG_LOAD_SPLIT=0 (test aid): as before.
  bool LoadRows(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                uint32_t first_tile, uint32_t tile_count);
  bool split_loads_ = true;
  // The clear of LoadRange: false for a format whose texel a clear cannot give exactly.
  // `run_length` (nonzero): the tiles are rows of that many, a pitch apart.
  bool ClearTiles(gfx::CommandList* list, RenderTarget& rt, uint32_t first_tile, uint32_t tile_count,
                  uint32_t value, uint32_t run_length = 0);
  // LoadRange for `rows` rows of `columns` tiles from `first_tile`, a pitch apart.
  void LoadBand(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                uint32_t first_tile, uint32_t columns, uint32_t rows);
  std::vector<gfx::Rect> uniform_rects_;
  // A load of tiles that another render target holds, every one of them: taken straight from it
  // - one pass that reads its samples and packs each dword as its dump would store it, the dump
  // into the EDRAM buffer and the read back from there left out; the same bits as the dump and
  // load. 32bpp colour from colour or depth from depth, at resolution scale 1, no tile of the
  // range constant in the holder (that has a cheaper way), none with a value only noted for the
  // EDRAM buffer in a row past the holder's height (its samples would come from the buffer;
  // under the holder's own rows a noted value is never read: FM4_DEBUG_DIRECT_HANDOVER_NOTED=0,
  // a test aid, refuses those too). The caller makes rt the owner; the EDRAM buffer does not
  // hold the tiles then. False (nothing done) if the load is not that. run_length as Load's.
  // FM4_DEBUG_DIRECT_HANDOVER=0 (test aid): never; =2: depth also on a host without stencil
  // reference output (its 9 passes), so a PC takes the hand-overs the Deck does.
  bool DirectHandover(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                      uint32_t first_tile, uint32_t tile_count, uint32_t run_length = 0);
  bool direct_handovers_ = true;
  bool direct_depth_any_host_ = false;
  bool direct_handover_noted_old_ = false;
  gfx::Ref<gfx::PipelineLayout> direct_load_root_signature_;  // b0 16 constants, table t0-t2
  std::map<std::array<uint32_t, 5>, gfx::Ref<gfx::Pipeline>> direct_load_pipelines_;
  gfx::Pipeline* GetDirectLoadPipeline(const RenderTarget& rt, const RenderTarget& source, uint32_t pass);
  gfx::Pipeline* GetLoadPipeline(const RenderTarget& rt, uint32_t pass);
  // A load pipeline: depth or color, the render target's DSV / UINT RTV format, sample count, pass.
  gfx::Ref<gfx::Pipeline> CreateLoadPipeline(bool depth, gfx::Format format, uint32_t samples_log2,
                                             uint32_t pass) const;
  // Builds every load pipeline a render target can need (a closed set: the host formats of the
  // storage formats, 1x / 2x / 4x, the stencil bit passes), on load_prebuild_.
  void PrebuildLoadPipelines();
  // A resolve copy at a resolution scale: the SDK's scaled copy shader writes the destination's
  // extent in the scaled store (its pages seeded from the shared memory where they hold no scaled
  // bytes of the texel size), which is then downscaled into the shared memory
  // (shaders\scaled_resolve.hlsl). The shared memory keeps holding guest bytes.
  bool ScaledCopy(gfx::CommandList* list, ViewAllocator allocate, void* context,
                  const rex::graphics::draw_util::ResolveInfo& info,
                  rex::graphics::draw_util::ResolveCopyShaderIndex shader,
                  const rex::graphics::draw_util::ResolveCopyShaderConstants& constants,
                  uint32_t groups_x, uint32_t groups_y, bool unswapped_source,
                  RenderTarget* direct, const Textures::HostTexture* host = nullptr);
  // Direct resolves (shaders\edram_resolve.hlsl): the render target a resolve
  // copy can read its source from instead of the EDRAM buffer - one that owns every tile of the
  // span (so its contents are the newest), with the resolve's storage format, sample count and
  // pitch, holding the span's rows - else null. FM4_DEBUG_RESOLVE_DIRECT (test aid): 0 turns
  // direct resolves and noted clears off, 2 keeps noted clears only.
  RenderTarget* DirectSource(const rex::graphics::draw_util::ResolveEdramInfo& edram_info,
                             uint32_t base, uint32_t row_length, uint32_t rows);
  // The copy of `shader` from `rt` into the destination the SDK's copy would bind: the view
  // `destination_view` (kViewShared*), or one of `destination_desc` made on `destination`.
  bool DirectCopy(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                  rex::graphics::draw_util::ResolveCopyShaderIndex shader,
                  const rex::graphics::draw_util::ResolveCopyShaderConstants& constants,
                  uint32_t destination_view, gfx::Resource* destination,
                  const gfx::ViewDesc* destination_desc, uint32_t groups_x, uint32_t groups_y,
                  const Textures::HostTexture* host = nullptr);
  // Whether DirectCopy can write `shader`'s copy into a host texture too (the HOST_DEST variants).
  static bool HostCopy(rex::graphics::draw_util::ResolveCopyShaderIndex shader) {
    using Index = rex::graphics::draw_util::ResolveCopyShaderIndex;
    return shader == Index::kFast32bpp1x2xMSAA || shader == Index::kFast32bpp4xMSAA ||
           shader == Index::kFull32bpp;
  }
  bool direct_ = true, direct_copies_ = true;  // noted clears; direct resolves
  // FM4_DEBUG_LAZY_SCENE_CLEAR=0 (test aid): oversized targets' resolve clears done at once, as before.
  bool lazy_clears_ = true;
  // FM4_DEBUG_GROW_OVERSIZED_CLEARS=0 (test aid): a resolve clear of an oversized target reaching rows its
  // resource does not hold leaves it at its size, as before (ClearOversized).
  bool grow_oversized_clears_ = true;
  // SetOversized: the oversized targets seen (their bases cap each other's tracked tiles).
  std::vector<RenderTarget*> oversized_targets_;
  // The one-pass scene's own rows shared: a 2x surface
  // and the XDK's 4x view of it at half the width (one base, one pitch in tiles: the same samples tile for
  // tile, exec\edram_footprint.h), both oversized, hold the same EDRAM rows past the tracked tiles. (One
  // surface in two formats at one sample count keeps its own rows apart, as before: the game draws all of
  // the second over them - a hand-over there cost a frame's worth of tiles and changed no image.)
  // Tracked per tile row of the group's (one base, depth or colour, pitch, raster): which target wrote the
  // row last, at which serial; before a target reads rows of its own (SyncOwnRows), those another target
  // wrote since it last held them are copied from that target - its tiles past the tracked ones dumped
  // into own_rows_ (the EDRAM buffer's layout at its tile addresses, never the EDRAM buffer itself) and
  // loaded into it (CopyOwnTiles); what it writes is noted (WroteOwnRows). Rows are guest rows.
  static bool OwnRowsShared(const RenderTarget& a, const RenderTarget& b) {
    return a.base == b.base && a.depth == b.depth && a.pitch_tiles == b.pitch_tiles && a.is_64bpp == b.is_64bpp &&
           a.samples_log2 >= 1 && b.samples_log2 >= 1 && a.samples_log2 != b.samples_log2 &&
           a.raster_x == b.raster_x && a.raster_y == b.raster_y;
  }
  static constexpr uint32_t kOwnTileRows = 512;  // tile rows tracked per group (rows past them: as before)
  struct OwnRowsGroup {
    uint32_t base = 0, pitch_tiles = 0;
    bool depth = false, is_64bpp = false;
    Ratio raster_x = Ratio(1), raster_y = Ratio(1);
    std::array<int32_t, kOwnTileRows> writer;  // render target index, -1 none
    std::array<uint64_t, kOwnTileRows> serial{};
  };
  std::vector<OwnRowsGroup> own_groups_;
  OwnRowsGroup& OwnGroupOf(const RenderTarget& rt);
  void SyncOwnRows(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& rt,
                   uint32_t row0, uint32_t row1);
  void WroteOwnRows(RenderTarget& rt, uint32_t row0, uint32_t row1);
  void CopyOwnTiles(gfx::CommandList* list, ViewAllocator allocate, void* context, RenderTarget& source,
                    RenderTarget& rt, uint32_t first, uint32_t count);
  // A resolve whose span's first tile the other of such a pair holds (another sample count than the
  // resolve's): the span's tracked tiles handed to the target of the resolve's own layout, so that it
  // reads them - and its own rows, SyncOwnRows - directly.
  void TakeSpanFromView(gfx::CommandList* list, ViewAllocator allocate, void* context,
                        const rex::graphics::draw_util::ResolveEdramInfo& edram_info, uint32_t base,
                        uint32_t row_length, uint32_t rows);
  gfx::Ref<gfx::Resource> own_rows_;  // made at the first hand-over, the EDRAM buffer's size
  gfx::ResourceState own_rows_state_ = gfx::ResourceState::kUnorderedAccess;
  uint64_t own_serial_ = 0;
  // A resolve clear of an oversized target's span (`span_rows` tile rows from its base): a host clear of
  // all of it (false: not one).
  bool ClearOversized(gfx::CommandList* list, const rex::graphics::draw_util::ResolveEdramInfo& edram_info,
                      uint32_t span_base, uint32_t span_rows, uint32_t value);
  gfx::Ref<gfx::PipelineLayout> direct_root_signature_;  // b0 constants, table t0-t1 + u0
  // By [shader][depth][msaa], at this model's scale (made at first use); the HOST_DEST ones by
  // [kind 0, 1, 6 as 0-2][depth][msaa], their layout with 4 more constants and u1.
  gfx::Ref<gfx::Pipeline> direct_pipelines_[9][2][2];
  gfx::Ref<gfx::Pipeline> host_pipelines_[3][2][2];
  // The specialised direct resolves (edram_resolve.hlsl SPECIALISED): the variant
  // made for a copy's constants, by shaders::kEdramResolveSpecialised index (made at first use), or -1.
  // FM4_DEBUG_RESOLVE_SPECIALISED=0 (test aid, the way back): every direct resolve on the general shaders.
  int SpecialisedIndex(const RenderTarget& rt, size_t kind,
                       const rex::graphics::draw_util::ResolveCopyShaderConstants& constants,
                       const Textures::HostTexture* host) const;
  std::vector<gfx::Ref<gfx::Pipeline>> specialised_pipelines_;
  bool specialised_ = true;
  gfx::Ref<gfx::PipelineLayout> host_root_signature_;
  // Copies a depth resolve's EDRAM span into unswapped_ with each tile's halves in sample order
  // (shaders\edram_unswap.hlsl); leaves unswapped_ readable by shaders.
  bool UnswapDepthSpan(gfx::CommandList* list, ViewAllocator allocate, void* context,
                       const rex::graphics::draw_util::ResolveEdramInfo& edram_info,
                       const rex::graphics::draw_util::ResolveInfo& info);
  void UavBarrier(gfx::CommandList* list);
  // The dump / load constants (edram.hlsli EdramConstants); at a rational scale five more: the ratio,
  // 0, and a rational raster's (TransferCount of them are set).
  std::array<uint32_t, 13> TransferConstants(const RenderTarget& rt, uint32_t first_tile,
                                             uint32_t tile_count) const;
  uint32_t TransferCount() const { return fractional_ ? 13u : 8u; }
 public:
  // Whether render targets may take a rational raster (a rational scale, or rational_rasters).
  bool rational_rasters() const { return fractional_; }

 private:

  // A rational scale: the
  // FRACTIONAL variants of the dumps, loads, direct resolves and the downscale, the EDRAM buffer's
  // copies by edram_resolve.hlsl BUFFER_SOURCE and its clears by edram_fill.hlsl clear (both in
  // place of the SDK's scaled shaders, which would write every slot). The whole-number scales
  // never take any of these.
  bool fractional_ = false;
  // The fraction tables (edram.hlsli FRACTION_TABLES): per pair of render target rasters, the
  // render target pixel of every slot and the slot of every pixel per axis, and the scale's own slots
  // (resolve destinations), so the FRACTIONAL dumps, loads and copies look a sample's place up instead of
  // dividing for it. Made at a raster's first use and kept with the model; bound after a dispatch's other
  // views (AllocateViews: `count` views, then the tables of `rt`'s rasters, the scale's for none).
  struct FractionTables {
    gfx::Ref<gfx::Resource> buffer, upload;
  };
  std::map<uint64_t, FractionTables> fraction_tables_;
  static void BuildFractionTables(const ResolutionScale& scale, Ratio raster_x, Ratio raster_y, uint32_t* out);
  gfx::Resource* FractionTablesFor(gfx::CommandList* list, Ratio raster_x, Ratio raster_y);
  DescriptorRange AllocateViews(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t count,
                                const RenderTarget* rt);
  // The ratio as the shaders take it (edram.hlsli fraction_ratio).
  uint32_t FractionRatio() const {
    return (scale_.x.p & 0x1FF) | (((scale_.x.q - 1) & 0x3F) << 9) | ((scale_.y.p & 0x1FF) << 15) |
           (((scale_.y.q - 1) & 0x3F) << 24);
  }
  // A resolve's rectangle's origin on its surface in guest pixels (x | y << 16): where the blocks of
  // its rows and columns are counted from (the surface at the resolve's original base).
  static uint32_t ResolveSurfaceOrigin(const rex::graphics::draw_util::ResolveInfo& info,
                                       const rex::graphics::draw_util::ResolveEdramInfo& edram_info,
                                       uint32_t original_base);
  // Whether a resolve leaves the rows of unused slots of its destination out: where every texture
  // over it counts its blocks as the copy does - texture origins lie whole 32-row macro tiles apart,
  // so a y denominator dividing 32. Otherwise every row is written (an unused one holding its block's
  // last host row), as the dense loads of a texture over part of a destination may read it.
  bool DestRowsSparse() const { return 32 % scale_.y.q == 0; }
  // The EDRAM buffer's rows of unused slots: dumps and clears leave them out (flags bit
  // 7), and each tile notes the row layout of its last such writer (sparse_, 1 + RowKey;
  // 0: every row holds a pixel). A surface of another layout over the tile - another
  // sample count (2x / 4x sample rows interleave with the slots) or another phase of the
  // blocks (a base a fraction of the period away) - reads rows the writer left out:
  // PrepareRows fills them from their blocks' last rows first (edram_fill.hlsl fill_rows).
  // Off by default (FM4_DEBUG_SPARSE_ROWS=1 turns it on, a test aid): FM4 draws 1x and 2x
  // / 4x surfaces over the same tiles all the time (the race frame 2600 at 3/2: 3,351
  // tiles filled for 4,384 dumped), so the fills cost what the rows left out save.
  bool sparse_rows_ = false;
  std::array<uint8_t, kTileCount> sparse_{};
  gfx::Ref<gfx::Pipeline> fill_rows_pipeline_;
  // A surface's row layout at a tile: its sample rows per pixel row, and its guest row at the tile's
  // first row modulo the y denominator (blocks repeat every q rows).
  uint8_t RowKey(uint32_t samples_log2, uint32_t surface_base, uint32_t surface_pitch, uint32_t tile) const {
    const uint32_t my = samples_log2 >= 1 ? 1 : 0;
    const uint32_t row = (((tile - surface_base) & (kTileCount - 1)) / std::max(surface_pitch, 1u)) * (16u >> my);
    return uint8_t(1 + (my | ((row % scale_.y.q) << 1)));
  }
  // Before a surface (samples_log2, surface_base, surface_pitch) reads `rows` rows of `row_length`
  // tiles from `base`, `pitch` apart: tiles left sparse by a writer of another layout are filled.
  void PrepareRows(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                   uint32_t row_length, uint32_t rows, uint32_t pitch, uint32_t samples_log2,
                   uint32_t surface_base, uint32_t surface_pitch);
  gfx::Ref<gfx::Pipeline> buffer_pipelines_[9];  // BUFFER_SOURCE, by shader
  gfx::Ref<gfx::Pipeline> fraction_clear_pipeline_;
  gfx::Ref<gfx::PipelineLayout> fraction_downscale_root_signature_;  // b0 16 constants, u0 + u1
  gfx::Ref<gfx::Pipeline> fraction_downscale_pipeline_;
  uint32_t resolve_dest_origin_ = 0;  // set_resolve_dest_origin
  uint32_t copy_surface_origin_ = 0;  // the copy's ResolveSurfaceOrigin (ScaledCopy, for DirectCopy)
  uint32_t copy_host_rows_ = 0;       // the copy's destination host rows when its unused rows are left out

  // Views that never change, created once in a CPU-only heap and copied into the executor's ring
  // (creating views is far slower than copying them).
  enum : uint32_t {
    kViewEdramRawUav,                              // dumps
    kViewEdramRawSrv,                              // loads, raw resolve sources
    kViewEdramClearUav,                            // R32G32B32A32_UINT: resolve clears
    kViewEdramTypedSrv,                            // + source bpe log2 (0-4): resolve sources
    kViewSharedUav = kViewEdramTypedSrv + 5,       // + dest bpe log2 (0-4): resolve destinations
    kViewSharedClampUav = kViewSharedUav + 5,      // R32_UINT: 16-bit signed clamps
    kViewSharedRawUav,                             // scaled resolves: seed / downscale
    kViewUnswappedRawUav,                          // 4x depth resolves: the unswapped copy
    kViewUnswappedRawSrv,
    kViewUnswappedTypedSrv,                            // + source bpe log2 (0-4)
    kViewOwnRowsRawUav = kViewUnswappedTypedSrv + 5,   // CopyOwnTiles: the own rows' dump
    kViewOwnRowsRawSrv,                                // and their load
    kViewRenderTargets,                                // + 2 per render target: its dump SRVs
  };
  // The resolve source view: the EDRAM buffer, or its unswapped copy (UnswapDepthSpan).
  uint32_t SourceView(const rex::graphics::draw_util::ResolveCopyShaderInfo& shader_info,
                      bool unswapped) const {
    const uint32_t log2 = std::min(uint32_t(shader_info.source_bpe_log2), 4u);
    if (unswapped) return shader_info.source_is_raw ? uint32_t(kViewUnswappedRawSrv) : kViewUnswappedTypedSrv + log2;
    return shader_info.source_is_raw ? uint32_t(kViewEdramRawSrv) : kViewEdramTypedSrv + log2;
  }
  gfx::CpuDescriptor CpuView(uint32_t index) const { return {cpu_views_start_.ptr + uint64_t(index) * view_size_}; }
  void CopyViews(gfx::CpuDescriptor destination, uint32_t index, uint32_t count);
  // The kViewShared* views for this shared memory buffer (created on first use).
  void PrepareSharedMemoryViews(gfx::Resource* shared_memory);
  gfx::Ref<gfx::DescriptorHeap> cpu_views_;
  gfx::CpuDescriptor cpu_views_start_{};
  gfx::Resource* cpu_views_shared_memory_ = nullptr;

  gfx::Device& device_;
  ResolutionScale scale_;
  uint32_t edram_bytes_ = 0;  // 10 MB * scale area
  gfx::Ref<gfx::Resource> edram_;
  gfx::ResourceState edram_state_ = gfx::ResourceState::kUnorderedAccess;
  std::array<int32_t, kTileCount> owner_;
  std::array<bool, kTileCount> edram_current_;
  // Tiles whose every sample in the EDRAM buffer holds uniform_value_ (a 32bpp resolve clear covered
  // them whole and no dump wrote them since).
  std::array<bool, kTileCount> uniform_{};
  std::array<uint32_t, kTileCount> uniform_value_{};
  // Uniform tiles whose value is not in the EDRAM buffer yet (a constant render target's dump,
  // RenderTarget::Constant): Materialize writes it before anything reads the buffer there.
  std::array<bool, kTileCount> virtual_{};
  // Writes the uniform value of the virtual tiles among `rows` rows of `row_length` tiles from
  // `base`, `pitch` apart, into the EDRAM buffer (shaders\edram_fill.hlsl).
  void Materialize(gfx::CommandList* list, ViewAllocator allocate, void* context, uint32_t base,
                   uint32_t row_length, uint32_t rows, uint32_t pitch);
  gfx::Ref<gfx::Pipeline> fill_pipeline_;
  // FM4_DEBUG_EDRAM_LOAD_ALL=1 (test aid): every transfer as before the - no uniform loads,
  // clears dump everything they touch.
  bool load_all_ = false;
  // Raised whenever owner_ changes or a tile becomes current in the EDRAM buffer.
  uint64_t ownership_epoch_ = 1;
  std::vector<std::unique_ptr<RenderTarget>> render_targets_;
  std::map<std::array<uint32_t, 6>, RenderTarget*> render_target_map_;
  // The last bindings looked up (every draw asks for the same few; render targets are never
  // destroyed, so the pointers stay valid).
  struct RecentTarget {
    Binding binding;
    RenderTarget* rt = nullptr;
  };
  std::array<RecentTarget, 4> recent_targets_{};
  uint32_t recent_next_ = 0;
  uint64_t state_epoch_ = 0;
  // Raised whenever a render target's contents may change other than by a resolve's clear (draws,
  // take-overs, growth, pending clears done): with ownership_epoch_, what a repeated copy tests.
  uint64_t content_serial_ = 0;
  // The last direct copy (Resolve): its resolve, source and destination texture, and the serials then.
  struct LastCopy {
    bool valid = false;
    rex::graphics::draw_util::ResolveInfo info;
    const RenderTarget* source = nullptr;
    const gfx::Resource* host = nullptr;
    uint64_t ownership_epoch = 0, content_serial = 0;
  };
  LastCopy last_copy_;
  bool repeat_copies_ = true;  // FM4_DEBUG_RESOLVE_REPEAT=0 (test aid): every copy made
  gfx::Ref<gfx::DescriptorHeap> rtv_heap_, dsv_heap_;
  uint32_t rtvs_used_ = 0, dsvs_used_ = 0, rtv_size_ = 0, dsv_size_ = 0, view_size_ = 0;

  gfx::Ref<gfx::PipelineLayout> transfer_root_signature_;  // b0 constants, table t0-t1 + u0
  gfx::Ref<gfx::Pipeline> dump_pipelines_[4];  // color, color MSAA, depth, depth MSAA
  gfx::Ref<gfx::PipelineLayout> load_root_signature_;  // b0 constants, table t0
  // Load pipelines by {depth, format, samples_log2, pass}: built ahead by load_prebuild_, else by
  // the draw thread at first use.
  std::mutex load_mutex_;
  std::map<std::array<uint32_t, 4>, gfx::Ref<gfx::Pipeline>> load_pipelines_;
  std::thread load_prebuild_;
  std::atomic<bool> stop_prebuild_{false};
  gfx::Ref<gfx::PipelineLayout> resolve_root_signature_;  // SDK resolve copy
  std::vector<gfx::Ref<gfx::Pipeline>> resolve_pipelines_;
  gfx::Ref<gfx::Pipeline> clamp_signed_16_pipeline_;  // ResolveInfo::clamp_signed_integer_16
  gfx::Ref<gfx::PipelineLayout> clear_root_signature_;  // SDK resolve clear
  gfx::Ref<gfx::Pipeline> clear_pipelines_[2];          // 32bpp, 64bpp
  // Resolution scale (scaled_resolve.hlsl): b0 constants, table u0 scratch + u1 shared memory.
  gfx::Ref<gfx::PipelineLayout> scaled_root_signature_;
  gfx::Ref<gfx::Pipeline> seed_pipeline_, downscale_pipeline_, downscale_box_pipeline_;
  gfx::Ref<gfx::Pipeline> unswap_pipeline_;
  gfx::Ref<gfx::Resource> unswapped_;  // EDRAM-sized, created on first use
  gfx::ResourceState unswapped_state_ = gfx::ResourceState::kUnorderedAccess;
  ScaledResolves* scaled_resolves_ = nullptr;
  bool stencil_reference_output_ = false;
  bool programmable_sample_positions_ = false;
  bool xenos_2x_positions_ = false;
  Stats stats_;
};

}  // namespace renderer::exec
