// PipelineCache: the native renderer's pipelines at each raster scale, kept beyond
// any one executor, and the pipeline store they record into and precompile from. An
// executor is made for one resolution scale; when the scale changes, the renderer
// makes a new executor and takes the pipelines of the new scale from here - built
// already if that scale was used before, otherwise precompiled in the background
// from the store while the draws that come first build what they need themselves.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "exec/pipelines.h"
#include "gfx/device.h"
#include "exec/scale.h"

namespace renderer::exec {

class PipelineGuard;
class PipelineStore;

class PipelineCache {
 public:
  struct Options {
    // The store's folder (created if missing); empty: no store - pipelines are built at first
    // use, as without precompile.
    std::filesystem::path store_directory;
    // Precompile worker threads: -1 = a quarter of the logical processors (1-4); 0 = none (the
    // stored pipelines are then built inside Get, before it returns).
    int32_t threads = -1;
    // The key list shipped with the program (PipelineKeyBase); empty, missing, of
    // another version or unreadable: none, as before it existed.
    std::filesystem::path key_list;
    // The workers' order (Pipelines::set_cover_first): keys that bring new driver cache units
    // first (true), or as taken (false, for comparison runs).
    bool cover_first = true;
  };

  PipelineCache(gfx::Device& device, Options options);
  ~PipelineCache();  // stops the workers, then writes what the store has pending
  PipelineCache(const PipelineCache&) = delete;
  PipelineCache& operator=(const PipelineCache&) = delete;

  // The pipelines at `scale`'s raster (made on first use; keep them for an Executor at that
  // scale). The stored keys start precompiling for it in the background, and the workers of the
  // scale used before stop. Draw thread (or before draws start).
  Pipelines& Get(const ResolutionScale& scale);
  // The pipelines at that raster, used alongside the current scale's (the scene
  // drawn smaller for FSR upscaling): made on first use and precompiling the stored keys too; the
  // current scale's keep running. Draw thread.
  Pipelines& Alongside(Ratio raster_x, Ratio raster_y);
  // No raster is used alongside the current scale's any more (the shaders the game creates then
  // go to the current scale's pipelines only, and the alongside set's workers stop until it is
  // used again).
  void NoAlongside();

  // Whether a key list was loaded: only then are the game's shader creations of use.
  bool WantsShaderLoads() const { return !base_.keys.empty(); }
  // Shaders the game created (any order, each once): those a listed key uses and the store lacks
  // are kept, and the listed keys they complete start precompiling at the scales in use. Draw
  // thread.
  void ShaderLoads(std::vector<ShaderLoad>& loads);
  // What the settings in effect draw (PipelineKeyBase::likely_samples / likely_motion): listed
  // keys taken from now on that they do not draw are precompiled after the others. Draw thread
  // (or before draws start).
  void SetLikely(uint32_t samples, bool motion) {
    base_.likely_samples = samples;
    base_.likely_motion = motion;
  }

  // What is left of the precompile the settings draw, at the current scale and the one used
  // alongside it (Pipelines::LikelyPending). Draw thread.
  uint32_t LikelyPending() const;
  // Their workers at normal priority while on (Pipelines::SetWorkersBoost). Draw thread.
  void BoostWorkers(bool on);

  // One line for the renderer's periodic report: what the current scale's pipelines hold, the
  // precompile, and what the draw thread had to build or wait for.
  std::string Report() const;
  const PipelineStore* store() const { return store_.get(); }
  uint32_t threads() const { return threads_; }

 private:
  void Attach(Pipelines& pipelines);

  gfx::Device& device_;
  Options options_;
  uint32_t threads_ = 0;
  std::unique_ptr<PipelineStore> store_;
  // The crash guard in the store's folder: every build marked in flight, and the
  // pipelines a crash left unfinished kept out of the precompile.
  std::unique_ptr<PipelineGuard> guard_;
  PipelineKeyBase base_;
  uint32_t shader_loads_ = 0;  // the game's shader creations seen
  bool boosted_ = false;       // BoostWorkers
  Pipelines* alongside_ = nullptr;
  // Declared after the store: destroyed (workers stopped) before it.
  std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<Pipelines>> pipelines_;
  Pipelines* current_ = nullptr;
};

}  // namespace renderer::exec
