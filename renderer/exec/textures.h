// Textures: guest textures loaded from the shared memory buffer into host textures, their SRVs
// and the samplers for the DXBC translator's bindful texture/sampler bindings. Ported from the
// SDK's texture cache (BSD-3, Xenia-derived): src\graphics\pipeline\texture\cache.cpp
// (BindingInfoFromFetchConstant, GuestToHostSwizzle, the load shader table) and
// src\graphics\d3d12\texture_cache.cpp (host formats, LoadTextureDataFromResidentMemoryImpl,
// FindOrCreateTextureDescriptor, WriteActiveTextureBindfulSRV, GetSamplerParameters,
// WriteSampler). The load compute shaders are the SDK's precompiled ones.
//
// Unlike the SDK cache, nothing watches guest memory: a texture is identified by its fetch
// constant plus the recorded versions of its base and mip memory, so a changed version is a
// different texture.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/pipeline/shader/dxbc.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/xenos.h>

#include "exec/scaled_resolves.h"
#include "gfx/command_list.h"
#include "gfx/device.h"

namespace renderer::exec {

// A shader-visible descriptor range for one use (the executor's per-submission heaps).
struct DescriptorRange {
  gfx::CpuDescriptor cpu{};
  gfx::GpuDescriptor gpu{};
};

class Textures {
 public:
  explicit Textures(gfx::Device& device)
      : device_(device),
        heaps_(device.CreateTexturePool()),
        packed_422_(device.features().packed_422_textures),
        unaligned_block_(device.features().unaligned_block_textures) {}
  bool Initialize();

  // The memory versions a draw's textures were recorded with (0 when not referenced).
  struct Versions {
    uint64_t base = 0, mips = 0;
  };
  // At a resolution scale: textures whose memory scaled resolves wrote load from there, at scale
  // (ScaledResolves). Set before Initialize.
  void set_scaled_resolves(ScaledResolves* scaled) { scaled_resolves_ = scaled; }

  // Binds the fetch constants in used_mask: finds or creates their host textures and records the
  // loads of new ones into `list`. The shared memory buffer must already hold the recorded
  // bytes and be readable by shaders (NON_PIXEL_SHADER_RESOURCE). `allocate` hands out
  // shader-visible view descriptors for the load dispatches. The fetch constants in guest_mask load
  // at the guest's resolution (from the shared memory's 1x bytes) even where scaled resolve output
  // exists (the bloom chain's filters).
  using ViewAllocator = DescriptorRange (*)(void* context, uint32_t count);
  void Bind(gfx::CommandList* list, const rex::graphics::RegisterFile& regs,
            uint32_t used_mask, const std::array<Versions, 32>& versions,
            gfx::Resource* shared_memory, ViewAllocator allocate, void* allocate_context,
            uint32_t guest_mask = 0);

  // The texture the last Bind gave fetch constant `slot`, for use outside the executor (the
  // presented frontbuffer): its resource, unsigned view format and component mapping. False when
  // there is none.
  struct BoundTextureInfo {
    gfx::Resource* resource = nullptr;
    gfx::Format format = gfx::Format::kUnknown;
    uint32_t mapping = 0;
    uint32_t width = 0, height = 0;
    rex::graphics::xenos::TextureFormat guest_format{};
  };
  bool BoundTexture(uint32_t slot, BoundTextureInfo* out) const;

  // Swizzled signs of a bound fetch constant (system constants).
  uint8_t swizzled_signs(uint32_t fetch_constant) const {
    return bindings_[fetch_constant].swizzled_signs;
  }
  // Whether the last Bind gave a fetch constant a texture loaded at the resolution scale.
  bool is_scaled(uint32_t fetch_constant) const {
    const Binding& binding = bindings_[fetch_constant & 31];
    return binding.key.valid && binding.key.scaled && (binding.texture || binding.texture_signed);
  }

  // Copies the SRV for a translated shader's texture binding `index` of `bindings` (null when
  // unavailable).
  void WriteSrv(const std::vector<rex::graphics::DxbcShader::TextureBinding>& bindings, size_t index,
                gfx::CpuDescriptor destination);
  // Where WriteSrv copies from: the SRV in the non-shader-visible cache (or a null SRV). A cache
  // slot keeps its view until TakeReleases (retired textures free theirs only there), so equal
  // handles within one submission mean equal views.
  gfx::CpuDescriptor SrvSource(
      const std::vector<rex::graphics::DxbcShader::TextureBinding>& bindings, size_t index);
  // Raised whenever texture loads are recorded (compute pipelines of their own): the executor's
  // record of what its list has bound for draws is stale then (Executor::BoundState).
  uint64_t state_epoch() const { return state_epoch_; }
  // Test aid (FM4_DEBUG_EDRAM_TRACE): every texture load printed to stdout while set.
  void set_trace(bool on) { trace_ = on; }
  bool trace_ = false;
  uint32_t anisotropy() const { return anisotropy_; }
  // The sampler for a translated shader's sampler binding (fully initialized: no padding).
  gfx::SamplerDesc SamplerDesc(const rex::graphics::RegisterFile& regs,
                                 const rex::graphics::DxbcShader::SamplerBinding& binding) const;

  // Anisotropic filtering, an enhancement: 0 keeps the game's own
  // sampler state (the baseline); 2, 4, 8 or 16 raises every sampler that filters a mipmapped
  // texture linearly (minification and magnification) to at least that anisotropy. Samplers that
  // point-sample or read one level - render-target reads, lookup tables, fonts - keep the game's.
  void set_anisotropy(uint32_t max) { anisotropy_ = max; }
  // The sampler bindings SamplerDesc built (one per draw and binding): the anisotropy the game
  // asked for (by xenos::AnisoFilter: off, 1:1, 2:1, 4:1, 8:1, 16:1), how many filter a
  // mipmapped texture linearly, and how many of those set_anisotropy raised.
  struct SamplerStats {
    uint64_t bindings = 0, requested[6] = {}, mipmapped_linear = 0, raised = 0;
  };
  const SamplerStats& sampler_stats() const { return sampler_stats_; }
  // Counts bindings whose samplers the executor reused instead of building them again (the
  // difference SamplerDesc made to the stats when it built them).
  void CountReusedSamplers(const SamplerStats& delta) {
    sampler_stats_.bindings += delta.bindings;
    for (size_t i = 0; i < std::size(delta.requested); ++i) sampler_stats_.requested[i] += delta.requested[i];
    sampler_stats_.mipmapped_linear += delta.mipmapped_linear;
    sampler_stats_.raised += delta.raised;
  }

  // Resolves written straight into the textures that sample them. A texture over a recent
  // resolve destination (its base the resolve's RB_COPY_DEST_BASE, the same pitch, tiled 2D,
  // one level, a load shader that maps a guest dword to a host texel) is made
  // shader-writable; the resolves to that address then write its texels too (Edram::Resolve,
  // edram_resolve.hlsl HOST_DEST), and a later bind of the version they made takes it
  // without a load when their rectangles cover it and their extents are unchanged since.
  // Chain mode only (the executor's own resolve output is the truth there).
  struct ResolveDestination {
    uint32_t base = 0;          // RB_COPY_DEST_BASE, physical
    uint32_t pitch_div_32 = 0;  // its row pitch in texels / 32 (the fetch constant's pitch)
    // The copy's texels in the destination and the texel of the copy's adjusted base, guest units.
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0, origin_x = 0, origin_y = 0;
    uint32_t extent_start = 0, extent_length = 0;
    uint64_t version = 0;  // the resolve's destination version
    bool scaled = false;   // at a resolution scale (textures over it load from scaled output)
  };
  // What a resolve copy writes into: the texture, its tracked state, the unsigned integer view of its
  // size class, the host texel of the destination's adjusted base and its host size, and
  // edram_resolve.hlsl's host_format bits.
  struct HostTexture {
    gfx::Resource* resource = nullptr;
    gfx::ResourceState* state = nullptr;
    gfx::Format view_format = gfx::Format::kUnknown;
    uint32_t origin_x = 0, origin_y = 0, width = 0, height = 0, format_bits = 0;
    const void* texture = nullptr;  // for Produced
    uint64_t generation = 0;
  };
  // Every resolve's destination (chain mode): where textures are made shader-writable.
  void NoteResolveDestination(const ResolveDestination& destination);
  // The texture a resolve to `destination` writes into, if any.
  bool HostTarget(const ResolveDestination& destination, HostTexture* out);
  // The resolve wrote it.
  void Produced(const HostTexture& target, const ResolveDestination& destination);
  // Every texture's written resolves forgotten (another memory version space: Executor).
  void ForgetHostWrites() {
    for (Texture* texture : host_textures_) texture->writes.clear();
  }
  // Whether [address, + length) is unchanged since `version` (the executor's MemorySource).
  using UnchangedSince = bool (*)(void* context, uint32_t address, uint32_t length, uint64_t version);
  void set_unchanged(UnchangedSince unchanged, void* context) {
    unchanged_ = unchanged;
    unchanged_context_ = context;
  }
  // The executor's record of its own writes into the shared memory (uploads and
  // resolves), a stamp per write: the newest stamp, and whether any page of [address, + length) was
  // written after `stamp`. Without it every new version loads the whole texture.
  using SharedWriteStamp = uint64_t (*)(void* context);
  using SharedWrittenSince = bool (*)(void* context, uint32_t address, uint32_t length, uint64_t stamp);
  void set_shared_writes(SharedWriteStamp stamp, SharedWrittenSince written, void* context) {
    shared_stamp_ = stamp;
    shared_written_ = written;
    shared_context_ = context;
  }
  // Off: every texture loads from the shared memory (FM4_DEBUG_HOST_RESOLVE=0, or the executor).
  void set_host_resolves(bool on) { host_resolves_ = on && host_resolves_allowed_; }
  bool host_resolves() const { return host_resolves_; }

  // Transitions every texture loaded since the last call to the shader resource state (after the
  // loads, before the draws).
  void FinishLoads(gfx::CommandList* list);
  // When the recorded work is submitted: the scratch buffers of its loads and the textures newer
  // versions replaced, for the caller to release once the GPU has executed it. The scratch arena
  // is reused from here on (later submissions execute after this one).
  std::vector<gfx::Ref<gfx::Resource>> TakeReleases();

  struct Stats {
    uint32_t textures = 0, loads = 0, reloads = 0, unsupported = 0, special_views_skipped = 0,
             retired = 0, evicted = 0;
    uint32_t scaled_loads = 0;  // loads from scaled resolve output
    // A rational scale: scaled loads through the dense gather, by guest
    // xenos::TextureFormat; textures over scaled resolve output loaded from the 1x copy instead
    // because they have mips (made ineligible at a rational scale) or are 3D.
    uint32_t dense_loads_by_format[64] = {};
    uint32_t dense_refused_mips = 0, dense_refused_3d = 0;
    // Loads whose scratch space did not fit the arena: a buffer each, created and released with the
    // submission (count, bytes, CPU time creating them).
    uint32_t scratch_buffers = 0;
    uint64_t scratch_buffer_bytes = 0;
    int64_t scratch_buffer_ns = 0;
    // CPU time creating new textures' resources (TextureHeaps::Create) and recording their first
    // loads (steady_clock ns), for the hitch report.
    int64_t create_ns = 0, first_load_ns = 0;
    // Shader-writable textures made over resolve destinations, resolves written
    // into them, binds that took the written texture without a load, and those that loaded it after
    // all (another version, a partial cover, a change since).
    uint32_t host_textures = 0;
    uint64_t host_writes = 0, host_hits = 0, host_misses = 0;
    // Reloads that loaded only the 32-row bands whose shared memory changed (and the
    // bands they loaded, of how many), and those with no band changed (nothing loaded).
    uint64_t partial_reloads = 0, partial_bands = 0, partial_bands_of = 0, unchanged_reloads = 0;
  };
  const Stats& stats() const { return stats_; }
  size_t texture_count() const { return textures_.size(); }
  uint64_t texture_bytes() const { return texture_bytes_; }
  uint64_t scratch_arena_size() const { return scratch_arena_size_; }
  // false (a test): the scratch arena stays at its first size (loads past it get a
  // buffer each, as before).
  void set_scratch_growth(bool grow) { scratch_growth_ = grow; }
  gfx::TexturePool::Stats heap_stats() const { return heaps_->stats(); }

  // Texture identity (the SDK's TextureKey fields).
  struct Key {
    uint32_t base_page = 0, mip_page = 0;
    uint32_t width_minus_1 = 0, height_minus_1 = 0, depth_or_array_size_minus_1 = 0;
    uint32_t pitch = 0, mip_max_level = 0;
    rex::graphics::xenos::DataDimension dimension{};
    rex::graphics::xenos::TextureFormat format{};
    rex::graphics::xenos::Endian endianness{};
    uint32_t tiled = 0, packed_mips = 0, signed_separate = 0;
    uint32_t scaled = 0;  // loaded at the resolution scale from scaled resolve output
    uint64_t base_version = 0, mips_version = 0;
    bool valid = false;
    bool operator==(const Key&) const = default;
    uint32_t width() const { return width_minus_1 + 1; }
    uint32_t height() const { return height_minus_1 + 1; }
    uint32_t depth_or_array_size() const { return depth_or_array_size_minus_1 + 1; }
  };

 private:
  struct KeyHasher {
    size_t operator()(const Key& key) const;
  };
  struct Texture {
    Key key;
    gfx::Ref<gfx::Resource> resource;
    uint64_t bytes = 0;      // of the resource (Device::TextureBytes)
    uint32_t last_used = 0;  // use_seconds_ when a draw last bound it
    uint32_t reloads = 0;    // new versions loaded into the resource (render-to-texture targets)
    gfx::ResourceState state = gfx::ResourceState::kCopyDest;
    // SRV descriptors in the non-shader-visible cache heap, by (signed, host swizzle).
    std::unordered_map<uint64_t, uint32_t> srvs;
    // Shader-writable over a resolve destination (HostWritable's view and
    // edram_resolve.hlsl host_format bits), and the resolves written into it since it was last loaded
    // or wholly written (their rectangles in its texels, guest units; their extents and versions).
    bool host = false;
    gfx::Format host_view = gfx::Format::kUnknown;
    uint32_t host_bits = 0;
    struct Write {
      uint32_t x0, y0, x1, y1, extent_start, extent_length;
      uint64_t version;
    };
    std::vector<Write> writes;
    // The resource resolves write into (the same size and format), swapped in at a bind that takes what they wrote:
    // until then the texture keeps what it held, as a load would leave it (a replayed frame binds the same versions
    // again, and keeps what the texture had).
    gfx::Ref<gfx::Resource> spare;
    gfx::ResourceState spare_state = gfx::ResourceState::kCopyDest;
    // The executor's shared memory write stamp when the resource last held exactly what a
    // load of its range gives (a load recorded then); 0 = not known (never loaded, or taken from
    // resolves' writes, or remade).
    uint64_t loaded_stamp = 0;
    // A scaled texture: the scaled resolve output's prune count at that load (ScaledResolves::prunes;
    // an extent dropped and made again holds other scaled bytes for the same guest bytes).
    uint64_t loaded_prunes = 0;
  };
  struct Binding {
    Key key;
    uint32_t host_swizzle = 0;
    uint8_t swizzled_signs = 0;
    Texture* texture = nullptr;         // unsigned (or both, when not separate)
    Texture* texture_signed = nullptr;  // signed, when the host data differs
    // What the binding was made from: Bind keeps it while the fetch constant and the memory
    // versions are the same and no texture was retired since (retirement frees textures).
    std::array<uint32_t, 6> fetch_dwords{};
    Versions versions;
    bool guest = false;  // asked for at the guest's resolution (Bind's guest_mask)
    uint64_t retire_generation = UINT64_MAX;
    // GetSrv results for this binding (unsigned, signed); kSrvUnknown until looked up.
    static constexpr uint32_t kSrvUnknown = UINT32_MAX - 1;
    uint32_t srv[2] = {kSrvUnknown, kSrvUnknown};
  };

  // Bindings made lately, direct-mapped by fetch constant and versions: Bind copies one instead of
  // making it again (finding the texture, working out whether it loads at scale) when a slot
  // gets a fetch constant another slot or an earlier draw had. Valid like a slot's own binding.
  std::array<Binding, 1024> recent_bindings_{};

  static Key KeyFromFetch(const rex::graphics::xenos::xe_gpu_texture_fetch_t& fetch,
                          uint8_t* swizzled_signs);
  // Whether a texture can load at scale: an uncompressed tiled format with scaled load shaders,
  // its base (and mips) each lying in one scaled extent, every page valid with its texel size.
  bool ScaledEligible(const Key& key);
  // The extent holding a texture's base (or mips) at scale; null if not all valid.
  ScaledResolves::Extent* ScaledSource(const Key& key, bool mips);
  // FM4_DEBUG_VERIFY_SCALED: loads a scaled texture's key again at 1x from the shared memory and
  // compares every level texel by texel on the GPU (shaders\scaled_verify.hlsl).
  // `host` (FM4_DEBUG_VERIFY_HOST_RESOLVE): a texture resolves wrote, against its
  // own key loaded again from the shared memory (or the scaled output), texel by texel.
  void VerifyScaled(Texture& texture, gfx::CommandList* list, gfx::Resource* shared_memory,
                    ViewAllocator allocate, void* allocate_context, bool host = false);
  bool debug_verify_scaled_ = false;
  gfx::Ref<gfx::PipelineLayout> verify_root_signature_;
  gfx::Ref<gfx::Pipeline> verify_pipeline_;
  gfx::Ref<gfx::Resource> verify_result_;  // [mismatches, first x | y << 16, slice | level << 16, bits]
  uint32_t verified_textures_ = 0;

 public:
  // FM4_DEBUG_VERIFY_SCALED: the result buffer (UNORDERED_ACCESS; null when off) and how many
  // scaled texture loads were checked.
  gfx::Resource* debug_verify_result() const { return verify_result_.get(); }
  uint32_t debug_verified_textures() const { return verified_textures_; }

 private:
  Texture* FindOrCreate(const Key& key, gfx::CommandList* list, gfx::Resource* shared_memory,
                        ViewAllocator allocate, void* allocate_context);
  // Whether a texture of `key` can be written by resolves: the typeless format of
  // its size class it is made in, the unsigned integer view they write through and the host_format
  // bits (edram_resolve.hlsl) without the endianness. And whether `key` lies over a noted resolve
  // destination (base, pitch, scale).
  bool HostWritable(const Key& key, gfx::Format* resource, gfx::Format* view, uint32_t* bits) const;
  bool OverResolveDestination(const Key& key) const;
  // Whether the resolves written into `texture` make the version `key` asks for (the hit test).
  bool HostCurrent(const Texture& texture, const Key& key) const;
  // A texture made before its address was noted gets shader-writable resources (at a reload).
  void MakeHost(Texture& texture);
  // A retired or evicted texture leaves host_textures_.
  void ForgetHost(const Texture* texture);
  struct NotedDestination {
    uint32_t pitch_div_32 = 0;
    bool scaled = false;
    bool refused = false;  // a shader-writable texture could not be made there
  };
  // By HostWritable's view kind (R32, R10G10B10A2, R8G8B8A8, R16G16 UINT): the device stores to it.
  bool host_views_writable_[4] = {};
  std::unordered_map<uint32_t, NotedDestination> noted_destinations_;  // by base address
  std::vector<Texture*> host_textures_;  // the current shader-writable ones
  UnchangedSince unchanged_ = nullptr;
  void* unchanged_context_ = nullptr;
  bool host_resolves_ = false;
  bool host_resolves_allowed_ = true;  // FM4_DEBUG_HOST_RESOLVE=0: never
  bool debug_verify_host_ = false;     // FM4_DEBUG_VERIFY_HOST_RESOLVE=1
  // `band_first` / `band_count`: only those 32-row bands of the base level
  // (0, 0: all of it); at a resolution scale their host rows.
  bool Load(Texture& texture, gfx::CommandList* list, gfx::Resource* shared_memory,
            ViewAllocator allocate, void* allocate_context, uint32_t band_first = 0, uint32_t band_count = 0);
  // A new version of a texture whose resource holds the previous load: only the bands of 32
  // rows whose shared memory pages the executor wrote since are loaded again (none: nothing). Returns
  // false (the caller loads it whole) when the texture is not eligible or its old contents are not known.
  bool PartialReload(Texture& texture, gfx::CommandList* list, gfx::Resource* shared_memory,
                     ViewAllocator allocate, void* allocate_context);
  SharedWriteStamp shared_stamp_ = nullptr;
  SharedWrittenSince shared_written_ = nullptr;
  void* shared_context_ = nullptr;
  bool partial_reloads_allowed_ = true;  // FM4_DEBUG_PARTIAL_RELOAD=0: always whole
  bool partial_reloads_scaled_ = true;   // FM4_DEBUG_PARTIAL_RELOAD_SCALED=0: scaled ones whole
  bool debug_verify_partial_ = false;    // FM4_DEBUG_VERIFY_PARTIAL_RELOAD=1
  uint32_t GetSrv(Texture& texture, bool is_signed, uint32_t host_swizzle);
  gfx::CpuDescriptor CacheHandle(uint32_t index) const {
    return {cache_start_.ptr + uint64_t(index) * view_descriptor_size_};
  }

  gfx::Device& device_;
  std::unique_ptr<gfx::TexturePool> heaps_;
  bool packed_422_;  // gfx::DeviceFeatures::packed_422_textures
  bool unaligned_block_;  // gfx::DeviceFeatures::unaligned_block_textures
  ScaledResolves* scaled_resolves_ = nullptr;
  gfx::Ref<gfx::PipelineLayout> load_root_signature_;
  std::vector<gfx::Ref<gfx::Pipeline>> load_pipelines_;
  std::vector<gfx::Ref<gfx::Pipeline>> load_pipelines_scaled_;  // at a scale; null: none
  // A rational scale (shaders\scaled_fraction.hlsl dense): a texture at scale is
  // gathered dense (HostEdge(width) x HostEdge(height)) into dense_ as untiled guest bytes, then
  // loaded from there by its 1x load shader, so every format converts as at 1x.
  bool fractional_ = false;
  gfx::Ref<gfx::PipelineLayout> dense_root_signature_;  // b0 16 constants, table t0 + u0
  gfx::Ref<gfx::Pipeline> dense_pipeline_;
  gfx::Ref<gfx::Pipeline> verify_fraction_pipeline_;
  gfx::Ref<gfx::Resource> dense_;  // grown as needed
  uint64_t dense_bytes_ = 0;
  gfx::ResourceState dense_state_ = gfx::ResourceState::kUnorderedAccess;
  // Gathers `key`'s base level at scale into dense_ (UNORDERED_ACCESS -> NON_PIXEL_SHADER_RESOURCE
  // afterwards): its rows `pitch` bytes apart, slices `slice_bytes`; only host rows [row_first, row_end)
  // when given (a band's). False if it cannot.
  bool GatherDense(const Key& key, gfx::CommandList* list, ViewAllocator allocate, void* allocate_context,
                   uint32_t dense_width, uint32_t dense_height, uint32_t pitch, uint32_t slice_bytes,
                   uint32_t row_first = 0, uint32_t row_end = UINT32_MAX);
  gfx::Ref<gfx::DescriptorHeap> null_srvs_;  // 2D array, 3D, cube
  gfx::Ref<gfx::DescriptorHeap> srv_cache_;
  gfx::CpuDescriptor null_start_, cache_start_;
  uint32_t srv_cache_used_ = 0;
  uint32_t view_descriptor_size_ = 0;
  std::unordered_map<Key, std::unique_ptr<Texture>, KeyHasher> textures_;
  // The texture of each key without its memory versions: a newer version retires the older one.
  std::unordered_map<Key, Texture*, KeyHasher> current_;
  std::vector<std::unique_ptr<Texture>> retired_;
  uint64_t retire_generation_ = 0;  // raised whenever a texture is retired
  std::unordered_set<Key, KeyHasher> debug_evicted_;  // FM4_DEBUG_EVICTION: evicted (unversioned)
  uint32_t anisotropy_ = 0;
  mutable SamplerStats sampler_stats_;
  uint64_t state_epoch_ = 0;
  // Eviction: a session loads textures for every track, car and menu it visits, and each
  // holds memory and SRV cache slots. Over a limit (bytes, the SRV cache 3/4 full, or a
  // count cap), the ones no draw bound for kEvictSeconds are retired a few a submission, the
  // longest unused first, until every measure is back under 15/16 of its limit; they are
  // loaded again if bound again. (A race binds ~1,300 textures, and the track's streaming
  // puts each lap's textures at other addresses: a race makes ~15 new ones a second. the
  // count limit was 2,500, reached in every race of a few minutes, and everything unused for
  // kEvictSeconds was retired in one submission - 1,249 to 2,568 at once in the reports.)
  static constexpr size_t kTextureBudget = 8192;
  static constexpr uint64_t kTextureBytesBudget = 3ull << 29;  // 1.5 GB
  static constexpr uint32_t kEvictSeconds = 60;
  static constexpr uint32_t kEvictPerSubmission = 4;
  static constexpr size_t kEvictCandidates = 256;  // the longest unused, taken in one scan
  // Whether a measure is over num/den of its limit.
  bool OverBudget(uint64_t num, uint64_t den) const;
  // While over a limit: retires up to kEvictPerSubmission textures (TakeReleases).
  void EvictSome();
  // Bindings (a slot's own, the recent ones) that point to a retired texture forget it: the others
  // keep theirs (an eviction does not raise retire_generation_).
  void ForgetBindings(const std::vector<const Texture*>& gone);
  bool evicting_ = false;
  // Candidates (last_used, key), the longest unused at the back; checked again when taken.
  std::vector<std::pair<uint32_t, Key>> evict_candidates_;
  uint32_t evict_scanned_seconds_ = UINT32_MAX;  // use_seconds_ of the last scan for candidates
  uint32_t evict_phases_logged_ = 0;
  uint32_t evict_phase_start_ = 0, evict_phase_count_ = 0;
  // Logs the first few textures that could not be created or loaded (they bind as null).
  void LogFailure(const Key& key, const char* reason);
  uint32_t failures_logged_ = 0;
  uint32_t debug_evictions_logged_ = 0, debug_recreations_logged_ = 0;
  // Budgets (FM4_TEXTURE_BUDGET=<textures>,<seconds> overrides the count and the age: a test aid).
  size_t texture_budget_ = kTextureBudget;
  uint32_t evict_seconds_ = kEvictSeconds;
  uint64_t texture_bytes_ = 0;
  uint32_t use_seconds_ = 0;        // seconds since the cache was created, at the last TakeReleases
  uint32_t evict_checked_seconds_ = UINT32_MAX;  // the limits are checked once a second
  std::chrono::steady_clock::time_point created_ = std::chrono::steady_clock::now();
  std::vector<uint32_t> srv_free_;
  std::vector<uint32_t> srv_retired_;  // a swapped texture's views: free from the next TakeReleases
  std::array<Binding, 32> bindings_{};
  std::vector<Texture*> loaded_;
  std::vector<gfx::Ref<gfx::Resource>> scratch_;  // loads that did not fit the arena
  // Load scratch space, suballocated until the next TakeReleases. It grows to what a
  // submission's loads needed, up to kScratchArenaMax: at a resolution scale the loads of the
  // scaled render-to-texture targets need several times the start size every frame, and a buffer
  // created and released per load cost the recording thread ~4 ms a frame at 4K.
  static constexpr uint64_t kScratchArenaSize = 64ull << 20;
  static constexpr uint64_t kScratchArenaMax = 1024ull << 20;
  gfx::Ref<gfx::Resource> scratch_arena_;
  uint64_t scratch_arena_size_ = kScratchArenaSize;
  uint64_t scratch_arena_used_ = 0;
  uint64_t scratch_needed_ = 0;  // what this submission's loads asked for in all
  bool scratch_growth_ = true;
  // The most a submission needed since scratch_window_start_ (seconds): a larger arena than that
  // needs gives the rest back when the window ends.
  uint64_t scratch_peak_ = 0;
  uint32_t scratch_window_start_ = 0;
  bool CreateScratchArena(uint64_t size);
  gfx::ResourceState scratch_arena_state_ = gfx::ResourceState::kUnorderedAccess;
  Stats stats_;
};

}  // namespace renderer::exec
