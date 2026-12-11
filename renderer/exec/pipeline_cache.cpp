#include "exec/pipeline_cache.h"

#include <algorithm>
#include <thread>

#include <fmt/format.h>

#include <rex/logging.h>

#include "exec/path_text.h"
#include "exec/pipeline_guard.h"
#include "exec/pipeline_store.h"

namespace renderer::exec {

PipelineCache::PipelineCache(gfx::Device& device, Options options)
    : device_(device), options_(std::move(options)) {
  threads_ = options_.threads >= 0
                 ? uint32_t(std::min(options_.threads, 16))
                 : std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u);
  const PipelineStore::KeyStamp stamp = {
      rex::graphics::DxbcShaderTranslator::Modification::kVersion, Pipelines::kKeyDerivationVersion};
  if (!options_.key_list.empty()) {
    std::vector<PipelineKey> keys;
    std::string report;
    if (PipelineStore::ReadKeyFile(options_.key_list, stamp, keys, report)) {
      base_.SetKeys(std::move(keys));
      REXLOG_INFO("[pipelines] key list {}: {}, {} shaders", PathText(options_.key_list), report,
                  base_.by_shader.size());
    } else {
      REXLOG_INFO("[pipelines] key list: {}", report);
    }
  }
  if (options_.store_directory.empty()) {
    REXLOG_INFO("[pipelines] no pipeline store: pipelines are built when first drawn");
    return;
  }
  store_ = std::make_unique<PipelineStore>();
  if (!store_->Open(options_.store_directory, stamp)) {
    REXLOG_ERROR("[pipelines] pipeline store: {}; pipelines are built when first drawn",
                 store_->open_report());
    store_.reset();
    return;
  }
  REXLOG_INFO("[pipelines] pipeline store {}: {}", PathText(options_.store_directory),
              store_->open_report());
  // The crash guard (exec\pipeline_guard.h), in the store's folder while this process
  // holds the store (a second process, read-only, neither guards nor reads it).
  if (!store_->read_only()) {
    guard_ = std::make_unique<PipelineGuard>();
    if (!guard_->Open(options_.store_directory, stamp) && guard_->crashed_count() == 0) {
      REXLOG_WARN("[pipelines] crash guard: {}", guard_->open_report());
    } else if (guard_->crashed_count()) {
      REXLOG_WARN("[pipelines] crash guard: {}; they are left out of the precompile and built "
                  "when a draw needs them",
                  guard_->open_report());
      for (const PipelineKey& key : guard_->found_in_flight()) {
        REXLOG_WARN("[pipelines] crash guard: the last run never finished building vs {:016X} "
                    "(modification {:016X}) ps {:016X} (modification {:016X}) - the graphics "
                    "driver crashed on it, or the game was closed during it",
                    key.vertex_shader_hash, key.vertex_modification, key.pixel_shader_hash,
                    key.pixel_modification);
      }
    }
  }
  if (const std::string line = device_.OpenShaderCache(options_.store_directory); !line.empty()) {
    REXLOG_INFO("[pipelines] {}", line);
  }
}

PipelineCache::~PipelineCache() {
  current_ = nullptr;
  pipelines_.clear();  // workers stopped before the store goes
}

namespace {
// A raster pair's map key: p per axis, q - 1 above it (whole rasters keep the plain numbers).
std::pair<uint32_t, uint32_t> RasterKey(Ratio x, Ratio y) {
  return {x.p | ((x.q - 1) << 16), y.p | ((y.q - 1) << 16)};
}
}  // namespace

Pipelines& PipelineCache::Get(const ResolutionScale& scale) {
  std::unique_ptr<Pipelines>& slot = pipelines_[RasterKey(scale.raster_x(), scale.raster_y())];
  Pipelines* pipelines = slot.get();
  if (current_ && current_ != pipelines) current_->Pause();
  if (!pipelines) {
    slot = std::make_unique<Pipelines>(device_, scale.raster_x(), scale.raster_y());
    pipelines = slot.get();
    Attach(*pipelines);
  } else {
    pipelines->Sync();  // keys recorded at other scales since, and restarts paused workers
  }
  current_ = pipelines;
  if (alongside_ == current_) alongside_ = nullptr;
  return *pipelines;
}

void PipelineCache::NoAlongside() {
  // Its workers stop too (an upscaler turned off): nothing draws at that raster now.
  if (alongside_ && alongside_ != current_) alongside_->Pause();
  alongside_ = nullptr;
}

Pipelines& PipelineCache::Alongside(Ratio raster_x, Ratio raster_y) {
  std::unique_ptr<Pipelines>& slot = pipelines_[RasterKey(raster_x, raster_y)];
  if (alongside_ && alongside_ != current_ && alongside_ != slot.get()) alongside_->Pause();
  if (!slot) {
    slot = std::make_unique<Pipelines>(device_, raster_x, raster_y);
    Attach(*slot);
  } else if (slot.get() != current_) {
    slot->Sync();  // keys recorded since, and its workers restarted if paused
  }
  if (slot.get() != current_) alongside_ = slot.get();
  return *slot;
}

void PipelineCache::Attach(Pipelines& pipelines) {
  if (store_ || !base_.keys.empty()) {
    pipelines.set_cover_first(options_.cover_first);
    if (boosted_) pipelines.SetWorkersBoost(true);
    pipelines.AttachStore(store_.get(), threads_, base_.keys.empty() ? nullptr : &base_,
                          guard_.get());
  }
}

void PipelineCache::ShaderLoads(std::vector<ShaderLoad>& loads) {
  if (loads.empty() || base_.keys.empty()) return;
  shader_loads_ += uint32_t(loads.size());
  bool kept = false;
  for (ShaderLoad& load : loads) {
    if (!base_.Uses(load.hash, load.stage)) continue;
    if (store_ && store_->HasShader(load.hash, load.stage)) continue;  // the pipelines have it
    base_.loaded.push_back(std::move(load));
    kept = true;
  }
  loads.clear();
  if (!kept) return;
  if (current_) current_->TakeShaderLoads();
  if (alongside_) alongside_->TakeShaderLoads();
}

uint32_t PipelineCache::LikelyPending() const {
  uint32_t pending = current_ ? current_->LikelyPending() : 0;
  if (alongside_ && alongside_ != current_) pending += alongside_->LikelyPending();
  return pending;
}

void PipelineCache::BoostWorkers(bool on) {
  // Every set: one paused now may be resumed during the hold (one made later: Attach).
  boosted_ = on;
  for (auto& [raster, pipelines] : pipelines_) {
    if (pipelines) pipelines->SetWorkersBoost(on);
  }
}

std::string PipelineCache::Report() const {
  if (!current_) return "pipelines: none yet";
  const Pipelines::Stats s = current_->stats();
  std::string line = fmt::format("pipelines at {}x{}: {} held, {} shaders ({} translations)",
                                 current_->raster_x().ToString(), current_->raster_y().ToString(), s.pipelines,
                                 s.shaders, s.translations);
  if (store_) {
    line += fmt::format("; store {} keys, {} shaders (+{} keys this session{})",
                        store_->keys().size(), store_->shaders().size(), store_->added_keys(),
                        store_->read_only() ? ", read-only" : "");
    if (s.stored) {
      line += s.precompile_remaining
                  ? fmt::format("; precompiling: {} of {} left on {} threads",
                                s.precompile_remaining, s.stored, s.threads)
                  : fmt::format("; precompiled {} on {} threads in {:.2f} s", s.stored,
                                s.threads, s.precompile_seconds);
      if (s.precompile_failed) line += fmt::format(" ({} failed)", s.precompile_failed);
    }
  }
  if (!base_.keys.empty()) {
    // The key list: its keys taken (once both shaders were known), and drawn so far.
    line += fmt::format("; key list {} keys: {} taken, {} drawn ({} of the game's shaders seen, "
                        "{} kept)",
                        base_.keys.size(), s.listed, s.listed_used, shader_loads_,
                        base_.loaded.size());
  }
  // What the draw thread built itself: stored keys the workers had not reached (should stay 0),
  // and keys new to the store (0 once the store has seen the scene).
  line += fmt::format("; draw thread built {} stored + {} new ({:.1f} ms, worst {:.2f} ms), "
                      "waited {} times ({:.1f} ms)",
                      s.built_stored, s.built_new, s.built_ms, s.built_worst_ms, s.waits, s.wait_ms);
  // The driver cache units (pipelines.h, UnitIds) the builds have compiled, and how many builds
  // brought one; the rest only linked compiled stages.
  if (s.units) {
    line += fmt::format("; {} driver cache units from {} of the builds ({} queued keys put behind "
                        "the others, their units built{})",
                        s.units, s.cover_built, s.deferred,
                        options_.cover_first ? "" : ", queue order");
  }
  return line;
}

}  // namespace renderer::exec
