// NVIDIA Streamline in FM4ever: the low-latency
// markers and Reflex (PC GRAPHICS > LOW LATENCY), and DLSS frame generation's plugin
// (gpu\framegen.cpp). FM4ever's own build of Streamline's MIT parts sits beside the exe
// (sl.interposer, sl.common, sl.reflex, sl.pcl; scripts\build\Build-Streamline.ps1); NVIDIA's
// frame-generation plugin and model are the player's own, in the data root's dlss\ (FM4ever Setup,
// NVIDIA DLSS). Loaded only on a PC with an NVIDIA GPU, at start (before the Direct3D device), and
// called through pointers: without the files or on other GPUs nothing of it is there and every call
// here does nothing.
//
// Frame generation's plugin only when it is wanted:
// having it in the plugin paths costs about 4 s of every start (its requirements asked of NGX at
// slInit, NGX started on the device). Without FRAME GENERATION at start, Streamline starts with
// Reflex and the markers alone, from bin\ only; the first swap chain made for DLSS frame generation
// restarts it with the plugin and the DLSS folder
// (LoadFrameGeneration: Streamline loads features at slInit only, and supports a restart after
// slShutdown).
#pragma once

#include <cstdint>
#include <string>

#include <d3d12.h>
#include <dxgi1_4.h>

#include "sl.h"
#include "sl_consts.h"
#include "sl_dlss_g.h"
#include "sl_pcl.h"
#include "sl_reflex.h"

namespace fm4::streamline {

// Fm4App::OnPreSetup, before the graphics device exists: loads and starts Streamline (slInit) on a
// PC with an NVIDIA GPU; with DLSS frame generation's plugin when `frame_generation` (it is to run
// from the start) and the player's files are there.
void Initialize(bool frame_generation);
// Streamline started (slInit succeeded).
bool Loaded();
// The Direct3D 12 device (gpu\framegen.cpp, at the first swap chain): Streamline's plugins start on
// it. Once; true when Streamline runs on it.
bool SetDevice(ID3D12Device* device);
bool DeviceSet();
// DLSS frame generation's plugin on `device` (the presenter's thread, at a swap chain made for it):
// Streamline restarted with it when it was started without (about 2 s; the latency markers and
// Reflex's sleep are skipped meanwhile, Reflex's mode applied again after). True when frame
// generation can run (FrameGen().supported).
bool LoadFrameGeneration(ID3D12Device* device);
// Before the device goes (the presenter's end).
void Shutdown();

// Low latency (Reflex through Streamline): available on this GPU and driver (a GeForce): the
// LOW LATENCY row shows. Known once the device is set.
bool LowLatencyAvailable();
// The Reflex mode for the next frames: 0 off, 1 on, 2 on + boost (the setting, raised to 1 while
// frame generation runs, as NVIDIA requires) and its frame limit in microseconds a frame (0
// none; frame generation under G-SYNC, gpu\framegen.cpp). Present thread.
void ApplyReflexMode(int mode, uint32_t frame_limit_us = 0);
int ReflexMode();
// The latency markers (PCL, thread-safe; frame = the game step: gpu\frame_timing.h
// GameStepOfGpuFrame). Nothing before the device is set.
void Marker(sl::PCLMarker marker, uint64_t frame);
// The game thread at the start of its frame's work (game\loop_rate.cpp): Reflex's sleep while its
// mode is on (it may move where in the frame the work starts, never the loop's rate), then the
// simulation's start marker.
void SimulationStart(uint64_t frame);
void SimulationEnd(uint64_t frame);

// DLSS frame generation (gpu\framegen.cpp). A copy (any thread).
struct FrameGenSupport {
  bool plugin = false;     // sl.dlss_g.dll in the DLSS folder
  bool tried = false;      // requested in the Streamline running now (supported is known)
  bool supported = false;  // Streamline says the GPU, driver and OS can run it
  std::string why;         // when not
};
FrameGenSupport FrameGen();
// Streamline's calls frame generation uses (null before the device is set; the presenter's thread).
struct Api {
  PFun_slSetFeatureLoaded* set_feature_loaded = nullptr;
  PFun_slUpgradeInterface* upgrade_interface = nullptr;
  PFun_slGetNewFrameToken* get_new_frame_token = nullptr;
  PFun_slSetConstants* set_constants = nullptr;
  PFun_slSetTagForFrame* set_tag_for_frame = nullptr;
  PFun_slFreeResources* free_resources = nullptr;
  PFun_slDLSSGSetOptions* dlssg_set_options = nullptr;
  PFun_slDLSSGGetState* dlssg_get_state = nullptr;
};
const Api& api();
// A frame's token (slGetNewFrameToken with the frame's index); null without Streamline.
sl::FrameToken* Token(uint64_t frame);

}  // namespace fm4::streamline
