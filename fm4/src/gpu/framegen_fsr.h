// AMD FSR frame generation: the FidelityFX SDK 2.3.0's frame generation and its
// frame generation swap chain (MIT; the signed
// amd_fidelityfx_framegeneration_dx12.dll next to the exe, through the loader the
// FSR upscaler uses). gpu\framegen.cpp's present hook uses it while UPSCALING is
// AMD FSR, as it uses NVIDIA's while it is DLSS: the swap chain made through the
// SDK (it paces the generated frames itself, on threads of its own), each frame's
// inputs given at its present, generation on where the frame allows it. AMD's
// guides followed: and frame-interpolation-swap-chain.md of the SDK.
#pragma once

#include <cstdint>
#include <string>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <rex/ui/d3d12/d3d12_presenter.h>

namespace renderer::exec {
struct FrameGenInputs;
}

namespace fm4::framegen {

class FsrFrameGen {
 public:
  using Present = rex::ui::d3d12::D3D12PresentHook::Present;

  // The SDK's loader and frame generation DLL next to the exe (FSR frame generation can run on any
  // D3D12 GPU that runs the game); `why` for the player when not.
  static bool Available(std::string* why);

  // The swap chain for the window through the SDK (its proxy, which presents on a queue of its
  // own). Not S_OK: nothing was made (the presenter makes its own).
  HRESULT CreateSwapChain(IDXGIFactory2* factory, ID3D12CommandQueue* queue, HWND hwnd,
                          const DXGI_SWAP_CHAIN_DESC1& desc, IDXGISwapChain1** out);
  bool Loaded() const { return swap_chain_context_ != nullptr; }
  // The presenter's swap chain is about to change (resize, HDR, release): generation's context goes
  // (made again at the next present); `released`: the swap chain's context too, before the presenter
  // lets go of the proxy (AMD's order).
  void BeforeSwapChainChange(bool released);
  void AfterSwapChainChange(uint32_t width, uint32_t height, DXGI_FORMAT format, bool hdr10);

  // Every present while the SDK's swap chain is in use: the frame's configuration, and with `in`
  // (generation on for this frame) its prepare pass recorded and executed on the present's queue
  // before the present. False: generation is off for it (or failed).
  bool BeforePresent(Present& p, const renderer::exec::FrameGenInputs* in, double frame_ms);
  // The frames generated since the last call (counted at the SDK's dispatch).
  uint32_t TakeGenerated();
  // Everything released (the presenter is gone).
  void Shutdown();

 private:
  struct Impl;
  Impl* impl_ = nullptr;
  void* swap_chain_context_ = nullptr;  // ffxContext
};

}  // namespace fm4::framegen
