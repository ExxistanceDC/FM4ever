// Pipelines: translated shaders, root signatures and pipeline state objects for recorded draws,
// following the host contract of the SDK's DXBC translator on its host render target path
// (bindful resources, no ROV). Ported from the SDK's D3D12 backend (BSD-3, Xenia-derived):
// src\graphics\exec\pipeline_cache.cpp (GetCurrent*ShaderModification,
// GetCurrentStateDescription, CreateD3D12Pipeline), command_processor.cpp (IssueDraw,
// GetRootSignature) and pipeline\render_target\cache.cpp (bound render targets in Update).
//
// Precompile: a draw's pipeline is found by its
// PipelineKey (pipeline_key.h). With a PipelineStore attached, every new key is recorded, and the
// keys already stored are built by worker threads in the background, in the order the game first
// used them - cover first (section 11.3): a key whose driver cache units (a translated shader with
// its root signature) are all compiled already is put behind the keys that bring new ones, since
// the driver then links it in about 1 ms instead of compiling it in 50-90. A draw whose pipeline
// is not ready builds it itself (a stored key not reached yet, or put behind) or waits for the
// worker building it - it is never skipped, deferred or reordered. One object per raster scale:
// the translator and the slope-scaled depth bias depend on it.
//
// Threads: Prepare, AttachStore, Sync and Pause belong to one thread at a time - the draw thread.
// Workers only build entries handed to them through the queue; each shader's translations are
// made under its own mutex (Shader::translations_ is not thread-safe), root signatures and
// geometry shaders under one more; an entry is published by an atomic state.
#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/graphics/pipeline/shader/dxbc.h>
#include <rex/graphics/pipeline/shader/dxbc_geometry_shader.h>
#include <rex/graphics/pipeline/shader/dxbc_translator.h>
#include <rex/graphics/register_file.h>
#include <rex/string/buffer.h>

#include "exec/pipeline_key.h"
#include "exec/scale.h"
#include "gfx/device.h"
#include "ir/frame_packet.h"

namespace renderer::exec {

class PipelineGuard;
class PipelineStore;

// Root parameters of every draw root signature. The order is FM4ever's; the registers and spaces are
// the translator's. After the base parameters come descriptor tables, each only when used, in
// this order: pixel textures, pixel samplers, vertex textures, vertex samplers.
enum RootParameter : uint32_t {
  kRootFetchConstants,
  kRootFloatConstantsVertex,
  kRootFloatConstantsPixel,
  kRootSystemConstants,
  kRootBoolLoopConstants,
  kRootSharedMemory,  // table: shared memory SRV (t0), then UAV (u0)
  // Root CBV (b5): the clip correction, a ClipCorrection (DxbcShaderTranslator::
  // set_clip_correction, set_delta_lanes) - zeros for the game's own draws, the upscaler's jitter
  // and motion matrix for the scene's, a real-wheel blur copy's turn for its copies. Root
  // constants earlier; the delta lanes made it larger than the root signature
  // has room for.
  kRootClipCorrection,
  kRootBaseCount,
};

// The clip correction's constants: clip-space position' = m * position (rows) when enable is
// nonzero; with kClipCorrectionKeepDepth a vertex in front of the eye at an NDC depth of at least
// keep_depth_from keeps it, z' = z * w' / w. Temporal upscaling (DxbcShaderTranslator::
// set_motion_vector_target): jitter is added to the host NDC position (times w) of every draw;
// motion vector variants write (previous NDC - this NDC) * motion_scale, the previous position
// being motion * the guest clip position (zeros: no motion data, -65504 written). The lane deltas
// are added to the turn lanes (exec::kTurnLanes, DxbcShaderTranslator::set_delta_lanes): a wheel
// drawn turned is shaded turned. The translator's layout keeps room for its eye and
// shift lanes, which FM4ever's shaders do not use (motion interpolation's, removed).
struct ClipCorrection {
  float m[4][4];
  uint32_t enable;
  float unused_eye_shift[6];  // the translator's eye lanes (vertex [4].yzw, pixel [5].xyz)
  float keep_depth_from;
  float motion[4][4];
  float jitter[2];
  float motion_scale[2];  // 0.5 * viewport width, -0.5 * viewport height
  float unused_lookup_shift[4];  // the translator's shift lanes ([11])
  float lane_delta[rex::graphics::DxbcShaderTranslator::kDeltaLaneCount];
};
constexpr uint32_t kClipCorrectionApply = 1, kClipCorrectionKeepDepth = 2;
constexpr uint32_t kClipCorrectionDwords = sizeof(ClipCorrection) / sizeof(uint32_t);
static_assert(kClipCorrectionDwords == 4 * rex::graphics::DxbcShaderTranslator::kClipCorrectionRows);
static_assert(kClipCorrectionDwords == 72);
// A draw's ClipCorrection in a constant buffer (a root CBV's address must be a multiple of 256).
constexpr uint32_t kClipCorrectionStride = 512;
static_assert(sizeof(ClipCorrection) <= kClipCorrectionStride);
// The render target index of motion vector variants' output (R16G16_FLOAT; FM4's scene draws
// write colour 0 only).
constexpr uint32_t kMotionVectorTarget = 1;
// Whether translated shaders apply the clip correction (FM4_DEBUG_NO_CLIP_CORRECTION=1: not, a
// test of its cost).
bool ClipCorrectionInShaders();

// Host formats of guest render targets (D3D12RenderTargetCache::GetColorDrawDXGIFormat /
// GetColorResourceDXGIFormat with gamma render targets as UNORM16 and the shader doing the gamma
// conversion; kUnknown when unsupported), and of depth buffers.
gfx::Format ColorDrawFormat(rex::graphics::xenos::ColorRenderTargetFormat format);
gfx::Format DepthFormat(rex::graphics::xenos::DepthRenderTargetFormat format);

// A shader as a draw uses it: microcode in the given byte order (a dump holds host order, the
// running game's command stream big-endian); dwords 0 when no shader is bound.
struct ShaderSource {
  uint64_t hash = 0;
  const uint32_t* ucode = nullptr;
  uint32_t dwords = 0;
  std::endian byte_order = std::endian::native;
};

// A shader the game created (fm4\src\gpu\shader_loads.h): the hash its draws will carry and the
// microcode in host byte order.
struct ShaderLoad {
  uint64_t hash = 0;
  uint32_t stage = 0;  // 0 vertex, 1 pixel
  std::vector<uint32_t> ucode;
};

// The key list shipped with the program: pipeline keys merged from many
// sessions, hashes and state only, and the shaders the game has created this
// session that its keys use. A listed key is precompiled as soon as both of its
// shaders are known - from the store, or created by the game while it loads -
// so a track, car or mode this install has not drawn before is built before its
// first draw. Owned by PipelineCache, written on the draw thread only.
struct PipelineKeyBase {
  std::vector<PipelineKey> keys;
  // Indices into keys by shader (bit 0 of the hash replaced by the stage, 1 = pixel).
  std::unordered_map<uint64_t, std::vector<uint32_t>> by_shader;
  // Shaders some listed key uses, in the order the game created them.
  std::vector<ShaderLoad> loaded;
  // What the settings in effect draw (PipelineCache::SetLikely): the scene's sample counts (bit
  // n: 1 << n samples) and whether motion vector variants are drawn (temporal upscaling). The list
  // holds keys of every setting its sessions used; a listed key these settings do not draw - at a
  // sample count the scene does not use, or a motion vector variant without an upscaler - is
  // precompiled after the others, so on a cold driver cache (~50 ms a pipeline on one thread) the
  // workers reach the ones the game is about to draw first. Single-sample keys count in every
  // setting (shadows, post, the interface and the menus' scene are 1x), except the race scene's
  // pass under the game's MSAA (Likely).
  uint32_t likely_samples = 0b111;
  bool likely_motion = true;

  void SetKeys(std::vector<PipelineKey> list);
  bool Uses(uint64_t hash, uint32_t stage) const;
  bool Likely(const PipelineKey& key) const;
};

class Pipelines {
 public:
  // Bumped when Prepare derives keys differently enough that stored keys are dead weight (the
  // store then sets its key file aside).
  static constexpr uint32_t kKeyDerivationVersion = 1;

  // raster_x / raster_y: host pixels per guest pixel of the render targets (the resolution scale,
  // 1 in its replicate test mode): the translator's pixel position and texture offset handling
  // and the slope-scaled depth bias follow it.
  explicit Pipelines(gfx::Device& device, Ratio raster_x = Ratio(1), Ratio raster_y = Ratio(1));
  ~Pipelines();  // stops the workers (after the pipeline each is building)
  Pipelines(const Pipelines&) = delete;
  Pipelines& operator=(const Pipelines&) = delete;
  Ratio raster_x() const { return raster_x_; }
  Ratio raster_y() const { return raster_y_; }

  struct DrawPipeline {
    // Null when the draw gets no pipeline; `skipped` says why (not all are errors).
    gfx::Pipeline* pipeline = nullptr;
    gfx::PipelineLayout* root_signature = nullptr;
    const char* skipped = nullptr;
    rex::graphics::DxbcShader* vertex_shader = nullptr;
    rex::graphics::DxbcShader* pixel_shader = nullptr;  // null: no pixel shader on the host
    rex::graphics::Shader::Translation* vertex_translation = nullptr;
    rex::graphics::Shader::Translation* pixel_translation = nullptr;
    // Bit 0 depth, bits 1-4 color render targets 0-3, as bound for the draw; their guest formats
    // (xenos::DepthRenderTargetFormat / ColorRenderTargetFormat) and EDRAM bases.
    uint32_t bound_render_targets = 0;
    std::array<uint32_t, 5> render_target_formats{};
    std::array<uint32_t, 5> render_target_edram_bases{};
    uint32_t msaa_samples = 1;
    uint32_t normalized_color_mask = 0;
    uint32_t normalized_depth_control = 0;
    // Whether the host pipeline can change the bound depth render target: depth writes, or stencil
    // with a write mask (false: it only tests).
    bool writes_depth_stencil = true;
    // How the draw is issued: the host topology, and whether the guest index stream must be
    // converted first (triangle fans, line loops) - the primitive processor's job.
    gfx::PrimitiveTopology topology = gfx::PrimitiveTopology::kUndefined;
    bool needs_index_conversion = false;
    // The motion vector variant (Prepare's `motion`): kMotionVectorTarget must be bound to the
    // motion vectors' R16G16_FLOAT render target.
    bool motion = false;
  };

  // `regs` is the draw's register file. `motion`: the motion vector variant where the draw
  // allows it (temporal upscaling, colour 0 written opaque or alpha-blended over, no
  // geometry shader, the target free). `depth_stencil_read_only`: the draw's depth and
  // stencil tests without their writes (the same pipeline when it writes neither).
  // `motion_opaque`: the motion vectors written whatever colour 0's blending, as an opaque
  // draw writes them (the real-wheel blur's layer copies). `record`: a new key goes into
  // the store (false: a test aid's variant, the debug tint, kept out of it). Draw thread.
  DrawPipeline Prepare(const ShaderSource& vertex_shader, const ShaderSource& pixel_shader,
                       const rex::graphics::RegisterFile& regs, bool motion = false,
                       bool depth_stencil_read_only = false, bool motion_opaque = false,
                       bool record = true);
  // The pipeline Prepare would want for this draw, built ahead by a worker when no draw has needed it yet (nothing is
  // waited for, nothing drawn): for a variant the executor knows a later frame will draw (a reversing lamp's copies,
  // before any car reverses). It goes into the store at its first draw. Without workers it is built here. Draw thread.
  void PrepareAhead(const ShaderSource& vertex_shader, const ShaderSource& pixel_shader,
                    const rex::graphics::RegisterFile& regs);

  // Precompile. Records new keys (and their shaders) in `store` from now on, and takes the keys
  // stored so far: their shaders are analyzed now, their pipelines built by `threads` worker
  // threads in the background (0: built here, before this returns). With `base`, its listed keys
  // whose shaders are known are taken too, and a listed key's first draw records it in the store.
  // With `guard` (exec\pipeline_guard.h) every build is marked in flight, and the keys
  // on its crash list are left out of the precompile: a draw that needs one builds it. The store,
  // the base and the guard must outlive this object; any may be null. Draw thread (or before draws
  // start).
  void AttachStore(PipelineStore* store, uint32_t threads, const PipelineKeyBase* base = nullptr,
                   PipelineGuard* guard = nullptr);
  // The workers' order (before AttachStore): cover first (true, the default) or as taken (false:
  // as before the cover-first order, for comparison runs).
  void set_cover_first(bool cover_first) { cover_first_ = cover_first; }
  // Takes keys the store gained since (recorded at another raster scale) and the base's shaders
  // created since, and restarts paused workers. Draw thread.
  void Sync();
  // Takes the base's shaders created since and queues the listed keys they complete, quietly (the
  // game creates shaders throughout a load). Draw thread, while this object's scale is in use.
  void TakeShaderLoads();
  // Another raster scale is in use: the workers stop after the pipeline each is building, until
  // the next Sync.
  void Pause();
  // Blocks until every stored key taken so far is built (tests, fpk).
  void WaitForPrecompile();
  // What is left of the precompile of the keys the settings in effect draw (PipelineKeyBase::
  // Likely): queued, or taken by a worker and not built yet; 0 while paused or without workers. A
  // race's hand-over waits on its loading screen until it is 0. Any thread.
  uint32_t LikelyPending();
  // While on, the workers run at normal priority instead of below it: the hand-over's
  // hold, when the game only shows its loading screen and waits for them. Draw thread.
  void SetWorkersBoost(bool on);
  // Dev tool (fpk, FPK_PIPELINE_UNITS=<file>): after WaitForPrecompile, one text line per
  // stored key in store order - its ordinal, the hash of its translated vertex and pixel shader
  // bytes, its root signature's key and its geometry shader's hash (0: none) - so a driver cache
  // unit (a shader's bytes plus its root signature) can be counted offline. False when the file
  // cannot be written.
  bool WriteUnitReport(const char* path);

  struct Stats {
    uint32_t shaders = 0, translations = 0, translation_failures = 0;
    uint32_t root_signatures = 0, pipelines = 0, pipeline_failures = 0;
    // Precompile: stored keys taken, built by workers (failed), still queued or building.
    uint32_t stored = 0, precompiled = 0, precompile_failed = 0, precompile_remaining = 0;
    uint32_t stored_missing_shaders = 0;  // stored keys whose shaders the store lacks (skipped)
    // The key list: listed keys taken (part of `stored`), and those a draw has used so far.
    uint32_t listed = 0, listed_used = 0;
    uint32_t threads = 0;
    double precompile_seconds = 0;  // of the last complete precompile (0 while running)
    // Draw thread: pipelines it built for stored keys not ready yet (should stay 0), for keys
    // not in the store (new: goes to 0 as the store fills), with their total and worst time; its
    // waits for a worker building the pipeline it needed.
    uint32_t built_stored = 0, built_new = 0;
    double built_ms = 0, built_worst_ms = 0;
    uint32_t waits = 0;
    double wait_ms = 0;
    // Driver cache units (a translated shader with its root signature) of the pipelines built so
    // far, the builds that brought one, and the queued keys put behind because theirs were built.
    uint32_t units = 0, cover_built = 0, deferred = 0;
  };
  Stats stats() const;

 private:
  enum Status : uint8_t { kQueued, kBuilding, kReady, kFailed };
  struct ShaderSlot {
    std::unique_ptr<rex::graphics::DxbcShader> shader;  // analyzed before the slot is visible
    std::mutex mutex;  // its translations
  };
  struct Entry {
    PipelineKey key;
    ShaderSlot* vs = nullptr;
    ShaderSlot* ps = nullptr;
    std::atomic<uint8_t> status{kQueued};
    bool from_store = false;  // or from the key list: precompiled
    bool record_on_use = false;  // a listed key the store lacks: recorded at its first draw
    uint8_t later = 0;  // queued behind the others: a listed key the settings do not draw
    // A listed key the settings draw that a shader the game has just created completed
    // (TakeShaderLoads): the game may draw it within a frame, so it is queued in a class
    // of its own, ahead of every key queued before (cover-first order within the class).
    bool urgent = false;
    // Its build claimed at least one driver cache unit no earlier build had (set by whichever
    // thread claimed them: a worker's check, or Build).
    std::atomic<bool> brings_units{false};
    // Written by the builder before the status becomes kReady / kFailed (release).
    gfx::Ref<gfx::Pipeline> state;
    gfx::PipelineLayout* root_signature = nullptr;
    rex::graphics::Shader::Translation* vertex_translation = nullptr;
    rex::graphics::Shader::Translation* pixel_translation = nullptr;
    const char* failure = nullptr;
  };

  ShaderSlot* GetShader(const ShaderSource& source, bool pixel);
  ShaderSlot* AddShader(uint64_t hash, bool pixel, const uint32_t* ucode, uint32_t dwords,
                        std::endian byte_order);
  rex::graphics::Shader::Translation* Translate(ShaderSlot& slot, uint64_t modification,
                                                rex::graphics::DxbcShaderTranslator& translator);
  gfx::PipelineLayout* GetRootSignature(const rex::graphics::DxbcShader& vertex_shader,
                                        const rex::graphics::DxbcShader* pixel_shader);
  const std::vector<uint32_t>& GetGeometryShader(rex::graphics::DxbcGeometryShaderKey key);
  // What a pipeline is made of, before its pipeline state: the translations, the root signature
  // and the geometry shader (null: none).
  struct Stages {
    rex::graphics::Shader::Translation* vertex = nullptr;
    rex::graphics::Shader::Translation* pixel = nullptr;
    gfx::PipelineLayout* root_signature = nullptr;
    const std::vector<uint32_t>* geometry = nullptr;
    const char* failure = nullptr;
  };
  // On any thread (translations made once per shader and modification); false: failed
  // (stages.failure says why).
  bool GetStages(const Entry& entry, rex::graphics::DxbcShaderTranslator& translator,
                 Stages& stages);
  // The driver cache units of a pipeline of these stages, one per stage: NVIDIA (measured on
  // 621.01) keeps a compiled stage under its shader bytes and the
  // root signature, and links a new pipeline of compiled stages in well under a millisecond.
  // Returns how many (1-3).
  static uint32_t UnitIds(const Stages& stages, uint64_t (&ids)[3]);
  // Translations, root signature and pipeline state of an entry, on any thread; false: failed
  // (entry.failure says why). Its units are claimed (see units_).
  bool Build(Entry& entry, rex::graphics::DxbcShaderTranslator& translator);
  // A worker's look at a queued entry before it builds it, in cover-first order: -1 = build it
  // now (its units claimed); otherwise the queue stage it goes back to - 1 when it brings some
  // new units but not all (built after the keys that bring only new ones), 2 when it brings none.
  // `stage`: the stage it was taken from (0 or 1).
  int CheckUnits(Entry& entry, rex::graphics::DxbcShaderTranslator& translator,
                 uint32_t stage);
  // Under queue_mutex_: the next entry in order (queues_ by class, then stage); null when none.
  Entry* PopLocked(uint32_t& stage);
  // Under queue_mutex_: a likely entry a worker took is done (built or not, or put back): logs
  // the likely keys' end when it was the last.
  void LikelyDoneLocked(const Entry* built);
  // Publishes a built entry and wakes the draw thread if it waits for it.
  void Finish(Entry& entry, bool built);
  // The base's shaders created since the last call, as slots; their ids into `arrived`.
  uint32_t TakeBaseShaders(std::vector<uint64_t>& arrived);
  // Entries for the listed keys that the shaders in `arrived` complete: those the settings in
  // effect draw into `queued`, the others into `later` (PipelineKeyBase::Likely).
  void QueueListed(const std::vector<uint64_t>& arrived, std::vector<Entry*>& queued,
                   std::vector<Entry*>& later);
  // Hands `queued` to the workers (built here without workers); `start` begins a new precompile
  // when none is running. `urgent`: ahead of what is queued already, in a class of their own - the
  // listed keys of shaders the game has just created, which it may draw within a frame. `later`
  // goes behind everything queued.
  void Enqueue(const std::vector<Entry*>& queued, std::chrono::steady_clock::time_point start,
               bool urgent = false, const std::vector<Entry*>& later = {});
  // A listed key's first draw: its shaders and key into the store.
  void RecordUse(Entry& entry);
  // Prepare, and with `ahead` PrepareAhead: the key's entry queued rather than built or waited for.
  DrawPipeline PrepareKey(const ShaderSource& vertex_shader, const ShaderSource& pixel_shader,
                          const rex::graphics::RegisterFile& regs, bool motion, bool depth_stencil_read_only,
                          bool motion_opaque, bool record, bool ahead);
  void StartWorkers();
  void WorkerMain();
  // The workers run below normal. While the draw thread waits for one to finish a
  // pipeline, Windows gets them back to normal (`waiting`), so a busy processor cannot leave the
  // draw thread waiting on a starved worker; Linux's nice 5 only gives them a smaller share.
  // Draw thread.
  void SetWorkersWaitedFor(bool waiting);
  // SetWorkersBoost's state: workers started meanwhile keep normal priority.
  std::atomic<bool> workers_boost_{false};
  // Every translator: the clip correction, the motion vector target and FM4's turn lanes
  // (exec::kTurnLanes).
  static void ConfigureTranslator(rex::graphics::DxbcShaderTranslator& translator);

  gfx::Device& device_;
  const Ratio raster_x_ = Ratio(1), raster_y_ = Ratio(1);
  const Ratio raster_scale_ = Ratio(1);  // max(raster_x, raster_y)
  rex::graphics::DxbcShaderTranslator translator_;  // the draw thread's
  rex::string::StringBuffer disassembly_;
  // Draw thread: shaders by microcode hash and stage (bit 0 of the key: pixel), pipelines by key.
  std::unordered_map<uint64_t, std::unique_ptr<ShaderSlot>> shaders_;
  std::unordered_map<PipelineKey, std::unique_ptr<Entry>, PipelineKeyHash> pipelines_;
  // Draw thread: each stage's last shader and the last pipeline entry Prepare found, looked at
  // before the maps.
  struct LastShader {
    uint64_t hash = 0;
    ShaderSlot* slot = nullptr;
  };
  LastShader last_shader_[2];
  // Behind the last shader, before the map: each stage's shaders by the top bits of their hash, one
  // to a slot (a frame draws with a few hundred shaders, and the map's node was a cache miss for
  // most draws that changed shader). A slot, once made, stays where it is.
  static constexpr uint32_t kShaderFrontBits = 10;
  LastShader shader_front_[2][1u << kShaderFrontBits];
  Entry* last_entry_ = nullptr;
  // Root signatures and geometry shaders, created by any builder under this mutex.
  std::mutex shared_mutex_;
  std::unordered_map<uint32_t, gfx::Ref<gfx::PipelineLayout>> root_signatures_;
  std::unordered_map<rex::graphics::DxbcGeometryShaderKey, std::vector<uint32_t>,
                     rex::graphics::DxbcGeometryShaderKey::Hasher>
      geometry_shaders_;

  // Precompile.
  PipelineStore* store_ = nullptr;
  const PipelineKeyBase* base_ = nullptr;
  PipelineGuard* guard_ = nullptr;
  uint32_t left_out_crashed_ = 0;  // stored or listed keys on the guard's crash list (not taken)
  size_t store_shaders_taken_ = 0, store_keys_taken_ = 0, base_shaders_taken_ = 0;
  uint32_t listed_ = 0, listed_used_ = 0;
  uint32_t threads_ = 0;
  std::mutex queue_mutex_;
  std::condition_variable queue_wake_;
  // The workers' queue, under queue_mutex_: [class][stage], taken in that order (QueueClass). Class
  // 0 = the urgent keys (listed keys a shader the game has just created completed), 1 =
  // the other keys the settings in effect draw, 2 = the rest (PipelineKeyBase::Likely). Stage 0 =
  // not looked at yet, 1 = brings some new units but not all, 2 = brings none: about 1 ms once its
  // units are built, so it waits behind every key of its class that compiles something (the draw
  // thread builds it itself if it needs it first). Without cover-first order every entry stays in
  // stage 0. Classes 0 and 1 are the likely keys (LikelyPending).
  static constexpr uint32_t kQueueClasses = 3;
  static uint32_t QueueClass(const Entry& entry) { return entry.urgent ? 0 : 1 + entry.later; }
  std::deque<Entry*> queues_[kQueueClasses][3];
  size_t queued_ = 0;  // entries in queues_
  bool LikelyQueuedLocked() const;  // any entry of classes 0 and 1
  bool cover_first_ = true;
  bool paused_ = false, stop_ = false;
  // The likely keys' progress since their queue last ran empty (under queue_mutex_): taken by a
  // worker and not done yet, built, and built bringing a new unit (the last of those when).
  uint32_t likely_in_flight_ = 0, likely_built_ = 0, likely_cover_ = 0, likely_deferred_ = 0;
  // Builds whose check claimed new units, still compiling, by class: that class's stage 2 waits.
  uint32_t cover_in_flight_[kQueueClasses] = {};
  std::chrono::steady_clock::time_point likely_start_, likely_last_unit_;
  // Driver cache units claimed so far (UnitIds), by any thread.
  mutable std::mutex units_mutex_;
  std::unordered_set<uint64_t> units_;
  std::atomic<uint32_t> cover_built_{0}, deferred_{0};
  std::vector<std::thread> workers_;
  std::atomic<uint32_t> precompile_remaining_{0};
  std::chrono::steady_clock::time_point precompile_start_;
  std::atomic<double> precompile_seconds_{0};
  uint32_t precompile_total_ = 0;  // taken since the queue last ran empty (for the log line)
  bool log_builds_ = false;        // FM4_DEBUG_PIPELINE_LOG: every draw-thread build
  uint32_t logged_stored_builds_ = 0;

  // Counters: the draw thread's plain, the rest atomic.
  struct Counters {
    std::atomic<uint32_t> translations{0}, translation_failures{0}, root_signatures{0};
    std::atomic<uint32_t> pipelines{0}, pipeline_failures{0};
    std::atomic<uint32_t> precompiled{0}, precompile_failed{0};
  } counters_;
  uint32_t shader_count_ = 0, stored_ = 0, stored_missing_shaders_ = 0;
  uint32_t stored_cut_shaders_ = 0;  // stored keys with a shader cut short, skipped
  std::atomic<uint32_t> built_stored_{0};  // also read by the worker that logs the end
  uint32_t built_new_ = 0, waits_ = 0;
  double built_ms_ = 0, built_worst_ms_ = 0, wait_ms_ = 0;
};

}  // namespace renderer::exec
