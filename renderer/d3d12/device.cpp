#include "d3d12/device.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <d3d12sdklayers.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/logging.h>

#include "d3d12/command_list.h"
#include "d3d12/create_device.h"
#include "d3d12/native.h"
#include "d3d12/snapshot_reader.h"
#include "d3d12/texture_heaps.h"

namespace renderer::d3d12 {

namespace {

constexpr const char* kSeverity[] = {"corruption", "error", "warning", "info", "message"};

// The debug layer's warnings and errors, except those that are expected and not problems:
// - buffers created in another state than COMMON (the runtime creates them in COMMON, and they
//   promote on first use);
// - TextureHeaps asking whether a texture may take the small 4 KB placement alignment (the
//   runtime's answer is the check);
// - a pixel shader writing a color output no render target is bound to (depth-only passes; the
//   writes are dropped, "This is OK"; the SDK's d3d12_debug filters it out too).
bool Reported(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id) {
  return severity <= D3D12_MESSAGE_SEVERITY_WARNING &&
         id != D3D12_MESSAGE_ID_CREATERESOURCE_STATE_IGNORED &&
         id != D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDALIGNMENT_SMALLRESOURCE &&
         id != D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET;
}

// Those in the log: the first few of each message, then a count now and then (a validation run
// can repeat one message every draw).
void __stdcall LogDebugMessage(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity,
                               D3D12_MESSAGE_ID id, LPCSTR description, void*) {
  if (!Reported(severity, id)) return;
  static std::mutex mutex;
  static std::unordered_map<int, uint64_t> counts;
  uint64_t count;
  {
    std::lock_guard lock(mutex);
    count = ++counts[int(id)];
  }
  if (count <= 5) {
    REXLOG_WARN("[d3d12 debug] {} #{}: {}", kSeverity[severity], int(id), description ? description : "");
  } else if (count % 1000 == 0) {
    REXLOG_WARN("[d3d12 debug] {} #{} seen {} times", kSeverity[severity], int(id), count);
  }
}

// The layer's objects are COM objects (d3d12\native.h): counted as such.
const gfx::ObjectCounting kComCounting = {
    [](void* object) { static_cast<IUnknown*>(object)->AddRef(); },
    [](void* object) { static_cast<IUnknown*>(object)->Release(); }};

}  // namespace

Device::~Device() {
  if (info_queue1_ && message_cookie_) info_queue1_->UnregisterMessageCallback(message_cookie_);
  if (fence_event_) CloseHandle(fence_event_);
}

void Device::LogDebugMessages() {
  if (!device_ || FAILED(device_.As(&info_queue1_))) return;  // no debug layer
  if (SUCCEEDED(info_queue1_->RegisterMessageCallback(LogDebugMessage, D3D12_MESSAGE_CALLBACK_FLAG_NONE,
                                                      nullptr, &message_cookie_))) {
    REXLOG_INFO("[d3d12 debug] the D3D12 debug layer is on: its warnings and errors go to this log");
  }
}

bool Device::Initialize(bool debug_layer, bool gpu_validation) {
  if (debug_layer) {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
      ComPtr<ID3D12Debug1> debug1;
      if (gpu_validation && SUCCEEDED(debug.As(&debug1))) debug1->SetEnableGPUBasedValidation(TRUE);
    }
  }
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_)))) return false;

  // The hardware adapter with the most dedicated video memory (FPK_WARP=1: the software
  // rasterizer, a second opinion on driver behaviour).
  ComPtr<IDXGIAdapter1> best;
  SIZE_T best_memory = 0;
  ComPtr<IDXGIAdapter1> adapter;
  if (FM4_TEST_ENV("FPK_WARP")) {
    ComPtr<IDXGIFactory4> factory4;
    if (SUCCEEDED(factory_.As(&factory4))) factory4->EnumWarpAdapter(IID_PPV_ARGS(&best));
  }
  for (UINT i = 0; !best && factory_->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc;
    adapter->GetDesc1(&desc);
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
    if (desc.DedicatedVideoMemory > best_memory &&
        SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                    nullptr))) {
      best = adapter;
      best_memory = desc.DedicatedVideoMemory;
    }
  }
  if (!best) return false;
  if (FAILED(D3D12CreateDevice(best.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)))) {
    return false;
  }
  DXGI_ADAPTER_DESC1 desc;
  best->GetDesc1(&desc);
  vendor_id_ = desc.VendorId;
  for (const wchar_t* c = desc.Description; *c; ++c) adapter_name_ += char(*c < 128 ? *c : '?');

  if (debug_layer) {
    device_.As(&info_queue_);  // null when the debug layer is not installed
    LogDebugMessages();
  }
  // GPU-based validation patches every shader; its default (full validation of every access)
  // takes over 10 minutes for one baseline capture. Resource state tracking alone checks what the
  // CPU-side layer cannot: the states of resources bound through descriptor tables.
  if (ComPtr<ID3D12DebugDevice1> debug_device; gpu_validation && SUCCEEDED(device_.As(&debug_device))) {
    D3D12_DEBUG_DEVICE_GPU_BASED_VALIDATION_SETTINGS settings = {};
    settings.MaxMessagesPerCommandList = 256;
    settings.DefaultShaderPatchMode = D3D12_GPU_BASED_VALIDATION_SHADER_PATCH_MODE_STATE_TRACKING_ONLY;
    debug_device->SetDebugParameter(D3D12_DEBUG_DEVICE_PARAMETER_GPU_BASED_VALIDATION_SETTINGS,
                                    &settings, sizeof(settings));
  }

  D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_))) ||
      FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator_))) ||
      FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(),
                                        nullptr, IID_PPV_ARGS(&list_))) ||
      FAILED(list_->Close()) ||
      FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    return false;
  }
  if (FAILED(queue_->GetTimestampFrequency(&timestamp_frequency_))) timestamp_frequency_ = 0;
  ReadDescriptorSizes();
  gfx::SetObjectCounting(&kComCounting);
  fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return fence_event_ != nullptr;
}

std::unique_ptr<gfx::Device> CreateDevice(bool debug_layer, bool gpu_validation) {
  auto device = std::make_unique<Device>();
  if (!device->Initialize(debug_layer, gpu_validation)) return nullptr;
  return device;
}

bool Device::InitializeShared(ID3D12Device* device, ID3D12CommandQueue* queue) {
  if (!device || !queue || FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_)))) return false;
  device_ = device;
  queue_ = queue;
  LogDebugMessages();  // when the SDK enabled the debug layer (d3d12_debug)
  ComPtr<IDXGIAdapter1> adapter;
  if (SUCCEEDED(factory_->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))) {
    DXGI_ADAPTER_DESC1 desc;
    adapter->GetDesc1(&desc);
    vendor_id_ = desc.VendorId;
    for (const wchar_t* c = desc.Description; *c; ++c) adapter_name_ += char(*c < 128 ? *c : '?');
  }
  if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator_))) ||
      FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(),
                                        nullptr, IID_PPV_ARGS(&list_))) ||
      FAILED(list_->Close()) ||
      FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    return false;
  }
  if (FAILED(queue_->GetTimestampFrequency(&timestamp_frequency_))) timestamp_frequency_ = 0;
  ReadDescriptorSizes();
  gfx::SetObjectCounting(&kComCounting);
  fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return fence_event_ != nullptr;
}

bool Device::SubmitAndWait(const std::function<void(gfx::CommandSink&)>& record) {
  std::lock_guard lock(submit_mutex_);
  if (!submit_sink_) submit_sink_ = std::make_unique<ListSink>(list_.Get(), queue_.Get(), fence_.Get());
  if (!submit_sink_->Begin(ToGfx(allocator_.Get()))) return false;
  record(*submit_sink_);
  if (!submit_sink_->Submit(++fence_value_)) return false;
  return WaitIdle();
}

bool Device::WaitIdle() {
  std::lock_guard lock(submit_mutex_);
  if (FAILED(queue_->Signal(fence_.Get(), ++fence_value_))) return false;
  if (fence_->GetCompletedValue() < fence_value_) {
    // (Without the event set, the wait below would never end.)
    if (FAILED(fence_->SetEventOnCompletion(fence_value_, fence_event_))) return false;
    WaitForSingleObject(fence_event_, INFINITE);
  }
  return device_->GetDeviceRemovedReason() == S_OK;
}

namespace {

const char* RemovedReasonName(HRESULT hr) {
  switch (hr) {
    case DXGI_ERROR_DEVICE_HUNG: return "DEVICE_HUNG (the GPU took too long: a driver timeout)";
    case DXGI_ERROR_DEVICE_REMOVED: return "DEVICE_REMOVED (the driver reset or removed the GPU)";
    case DXGI_ERROR_DEVICE_RESET: return "DEVICE_RESET (a badly formed command)";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL: return "INVALID_CALL";
    default: return "unknown";
  }
}

std::string Utf8(const wchar_t* text) {
  std::string out;
  for (; text && *text; ++text) out += char(*text < 128 ? *text : '?');
  return out;
}

}  // namespace

std::string Device::RemovalReport() const {
  if (!device_) return {};
  const HRESULT reason = device_->GetDeviceRemovedReason();
  if (reason == S_OK) return {};
  std::string out = "D3D12 device removed: " + std::string(RemovedReasonName(reason)) + " (0x";
  char hex[16];
  std::snprintf(hex, sizeof(hex), "%08lX)", static_cast<unsigned long>(reason));
  out += hex;
  ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
  if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&dred)))) return out + "\n  DRED: not available";
  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs = {};
  const HRESULT have_breadcrumbs = dred->GetAutoBreadcrumbsOutput1(&breadcrumbs);
  if (SUCCEEDED(have_breadcrumbs)) {
    int lists = 0, unfinished = 0;
    for (const D3D12_AUTO_BREADCRUMB_NODE1* node = breadcrumbs.pHeadAutoBreadcrumbNode; node;
         node = node->pNext) {
      ++lists;
      const uint32_t done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
      if (done >= node->BreadcrumbCount) continue;
      if (++unfinished > 4) continue;  // the first few are enough
      const uint32_t op = node->pCommandHistory ? uint32_t(node->pCommandHistory[done]) : 0xFFFFFFFFu;
      out += "\n  DRED: command list '" + Utf8(node->pCommandListDebugNameW) + "' on queue '" +
             Utf8(node->pCommandQueueDebugNameW) + "' stopped at operation " + std::to_string(done) +
             " of " + std::to_string(node->BreadcrumbCount) + " (D3D12_AUTO_BREADCRUMB_OP " +
             std::to_string(op) + ")";
    }
    out += "\n  DRED: " + std::to_string(lists) + " command lists recorded, " +
           std::to_string(unfinished) + " not finished by the GPU";
  } else {
    // E.g. after ID3D12Device5::RemoveDevice, which leaves no GPU fault to record.
    std::snprintf(hex, sizeof(hex), "0x%08lX", static_cast<unsigned long>(have_breadcrumbs));
    out += std::string("\n  DRED: no breadcrumbs (") + hex + ")";
  }
  D3D12_DRED_PAGE_FAULT_OUTPUT1 fault = {};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&fault)) && fault.PageFaultVA) {
    char va[32];
    std::snprintf(va, sizeof(va), "%016llX", static_cast<unsigned long long>(fault.PageFaultVA));
    out += std::string("\n  DRED: GPU page fault at ") + va;
    int n = 0;
    for (const D3D12_DRED_ALLOCATION_NODE1* a = fault.pHeadExistingAllocationNode; a && n < 4;
         a = a->pNext, ++n) {
      out += "\n    existing allocation '" + Utf8(a->ObjectNameW) + "' type " +
             std::to_string(int(a->AllocationType));
    }
    n = 0;
    for (const D3D12_DRED_ALLOCATION_NODE1* a = fault.pHeadRecentFreedAllocationNode; a && n < 4;
         a = a->pNext, ++n) {
      out += "\n    recently freed allocation '" + Utf8(a->ObjectNameW) + "' type " +
             std::to_string(int(a->AllocationType));
    }
  }
  return out;
}

std::string Device::TakeDebugMessages() {
  std::string out;
  if (!info_queue_) return out;
  const UINT64 count = info_queue_->GetNumStoredMessages();
  for (UINT64 i = 0; i < count; ++i) {
    SIZE_T size = 0;
    info_queue_->GetMessage(i, nullptr, &size);
    std::string buffer(size, '\0');
    auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
    if (SUCCEEDED(info_queue_->GetMessage(i, message, &size)) &&
        Reported(message->Severity, message->ID)) {
      out += std::string(kSeverity[message->Severity]) + " #" + std::to_string(int(message->ID)) + ": ";
      out.append(message->pDescription, message->DescriptionByteLength ? message->DescriptionByteLength - 1 : 0);
      out += '\n';
    }
  }
  info_queue_->ClearStoredMessages();
  return out;
}

gfx::Ref<gfx::Resource> Device::CreateBuffer(const gfx::BufferDesc& d) {
  static constexpr D3D12_HEAP_TYPE kHeaps[] = {D3D12_HEAP_TYPE_DEFAULT, D3D12_HEAP_TYPE_UPLOAD,
                                               D3D12_HEAP_TYPE_READBACK};
  const D3D12_HEAP_PROPERTIES heap = {kHeaps[size_t(d.heap)]};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = d.size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (d.shader_write) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ID3D12Resource* buffer = nullptr;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, Native(d.initial),
                                              nullptr, IID_PPV_ARGS(&buffer)))) {
    return nullptr;
  }
  return gfx::Ref<gfx::Resource>::Adopt(ToGfx(buffer));
}

uint8_t* Device::Map(gfx::Resource* buffer, bool read) {
  const D3D12_RANGE no_read = {0, 0};
  void* data = nullptr;
  if (FAILED(Native(buffer)->Map(0, read ? nullptr : &no_read, &data))) return nullptr;
  return static_cast<uint8_t*>(data);
}

void Device::Unmap(gfx::Resource* buffer) { Native(buffer)->Unmap(0, nullptr); }

gfx::GpuAddress Device::GpuAddressOf(gfx::Resource* buffer) {
  return Native(buffer)->GetGPUVirtualAddress();
}

gfx::Ref<gfx::QueryHeap> Device::CreateQueryHeap(gfx::QueryType type, uint32_t count) {
  const D3D12_QUERY_HEAP_DESC desc = {type == gfx::QueryType::kTimestamp
                                          ? D3D12_QUERY_HEAP_TYPE_TIMESTAMP
                                          : D3D12_QUERY_HEAP_TYPE_OCCLUSION,
                                      count, 0};
  ID3D12QueryHeap* heap = nullptr;
  if (FAILED(device_->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap)))) return nullptr;
  return gfx::Ref<gfx::QueryHeap>::Adopt(ToGfx(heap));
}

std::unique_ptr<gfx::Fence> Device::CreateFence() {
  ComPtr<ID3D12Fence> fence;
  if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return nullptr;
  return std::make_unique<Fence>(std::move(fence));
}

std::unique_ptr<gfx::BufferReader> Device::CreateBufferReader() {
  return std::make_unique<SnapshotReader>(device_.Get());
}

gfx::Ref<gfx::Resource> Device::CreateTexture(const gfx::TextureDesc& d, gfx::ResourceState initial,
                                              const gfx::ClearValue* clear) {
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = Native(d);
  D3D12_CLEAR_VALUE clear_value = {};
  if (clear) {
    clear_value.Format = Native(clear->format);
    if (d.usage & gfx::kTextureDepthStencil) {
      clear_value.DepthStencil = {clear->depth, clear->stencil};
    } else {
      std::memcpy(clear_value.Color, clear->color, sizeof(clear_value.Color));
    }
  }
  ID3D12Resource* texture = nullptr;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, Native(initial),
                                              clear ? &clear_value : nullptr, IID_PPV_ARGS(&texture)))) {
    return nullptr;
  }
  return gfx::Ref<gfx::Resource>::Adopt(ToGfx(texture));
}

gfx::TextureDesc Device::TextureDescOf(gfx::Resource* texture) { return ToGfx(Native(texture)->GetDesc()); }

uint64_t Device::TextureBytes(const gfx::TextureDesc& d) {
  const D3D12_RESOURCE_DESC desc = Native(d);
  return device_->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
}

uint64_t Device::CopyableFootprints(const gfx::TextureDesc& d, uint32_t first, uint32_t count,
                                    uint64_t offset, gfx::SubresourceFootprint* out) {
  const D3D12_RESOURCE_DESC desc = Native(d);
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[16];
  UINT rows[16];
  UINT64 row_bytes[16];
  UINT64 total = 0;
  for (uint32_t done = 0; done < count;) {
    const uint32_t n = std::min(count - done, 16u);
    UINT64 part = 0;
    device_->GetCopyableFootprints(&desc, first + done, n, offset + total, footprints, rows,
                                   row_bytes, &part);
    if (out) {
      for (uint32_t i = 0; i < n; ++i) {
        const D3D12_SUBRESOURCE_FOOTPRINT& f = footprints[i].Footprint;
        out[done + i] = {footprints[i].Offset,
                         {ToGfx(f.Format), f.Width, f.Height, f.Depth, f.RowPitch},
                         rows[i],
                         row_bytes[i]};
      }
    }
    total += part;
    done += n;
  }
  return total;
}

bool Device::ShaderWritable(gfx::Format format) {
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {Native(format)};
  return SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
         (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE);
}

std::unique_ptr<gfx::TexturePool> Device::CreateTexturePool() {
  return std::make_unique<TextureHeaps>(*this);
}

// The pipeline descriptions with the native layouts (gfx\pipeline.h), passed through as they are.
static_assert(sizeof(gfx::DescriptorRange) == sizeof(D3D12_DESCRIPTOR_RANGE) &&
              offsetof(D3D12_DESCRIPTOR_RANGE, OffsetInDescriptorsFromTableStart) ==
                  offsetof(gfx::DescriptorRange, offset));
static_assert(sizeof(gfx::StaticSampler) == sizeof(D3D12_STATIC_SAMPLER_DESC) &&
              offsetof(D3D12_STATIC_SAMPLER_DESC, ShaderVisibility) ==
                  offsetof(gfx::StaticSampler, visibility));
static_assert(sizeof(gfx::BlendDesc) == sizeof(D3D12_BLEND_DESC) &&
              offsetof(D3D12_RENDER_TARGET_BLEND_DESC, RenderTargetWriteMask) ==
                  offsetof(gfx::BlendTarget, write_mask));
static_assert(sizeof(gfx::RasterizerDesc) == sizeof(D3D12_RASTERIZER_DESC) &&
              offsetof(D3D12_RASTERIZER_DESC, ConservativeRaster) ==
                  offsetof(gfx::RasterizerDesc, conservative));
static_assert(sizeof(gfx::DepthStencilDesc) == sizeof(D3D12_DEPTH_STENCIL_DESC) &&
              offsetof(D3D12_DEPTH_STENCIL_DESC, BackFace) == offsetof(gfx::DepthStencilDesc, back));

gfx::Ref<gfx::PipelineLayout> Device::CreatePipelineLayout(const gfx::PipelineLayoutDesc& d) {
  D3D12_ROOT_PARAMETER parameters[32] = {};
  if (d.parameter_count > std::size(parameters)) return nullptr;
  for (uint32_t i = 0; i < d.parameter_count; ++i) {
    const gfx::LayoutParameter& p = d.parameters[i];
    D3D12_ROOT_PARAMETER& n = parameters[i];
    n.ParameterType = D3D12_ROOT_PARAMETER_TYPE(p.type);
    n.ShaderVisibility = D3D12_SHADER_VISIBILITY(p.visibility);
    switch (p.type) {
      case gfx::LayoutParameterType::kTable:
        n.DescriptorTable = {p.range_count, reinterpret_cast<const D3D12_DESCRIPTOR_RANGE*>(p.ranges)};
        break;
      case gfx::LayoutParameterType::kConstants:
        n.Constants = {p.shader_register, p.space, p.values};
        break;
      case gfx::LayoutParameterType::kConstantBuffer:
        n.Descriptor = {p.shader_register, p.space};
        break;
    }
  }
  D3D12_ROOT_SIGNATURE_DESC desc = {};
  desc.NumParameters = d.parameter_count;
  desc.pParameters = parameters;
  desc.NumStaticSamplers = d.static_sampler_count;
  desc.pStaticSamplers = reinterpret_cast<const D3D12_STATIC_SAMPLER_DESC*>(d.static_samplers);
  desc.Flags = d.vertex_input ? D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                              : D3D12_ROOT_SIGNATURE_FLAG_NONE;
  ComPtr<ID3DBlob> blob, error;
  ID3D12RootSignature* signature = nullptr;
  if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
      FAILED(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&signature)))) {
    return nullptr;
  }
  return gfx::Ref<gfx::PipelineLayout>::Adopt(ToGfx(signature));
}

gfx::Ref<gfx::Pipeline> Device::CreateGraphicsPipeline(const gfx::GraphicsPipelineDesc& d) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
  std::memset(&desc, 0, sizeof(desc));
  desc.pRootSignature = Native(d.layout);
  desc.VS = {d.vs.data, d.vs.size};
  desc.PS = {d.ps.data, d.ps.size};
  desc.GS = {d.gs.data, d.gs.size};
  std::memcpy(&desc.BlendState, &d.blend, sizeof(desc.BlendState));
  desc.SampleMask = d.sample_mask;
  std::memcpy(&desc.RasterizerState, &d.rasterizer, sizeof(desc.RasterizerState));
  std::memcpy(&desc.DepthStencilState, &d.depth_stencil, sizeof(desc.DepthStencilState));
  desc.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE(d.strip_cut);
  desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE(d.topology);
  desc.NumRenderTargets = d.render_target_count;
  for (uint32_t i = 0; i < 8; ++i) desc.RTVFormats[i] = Native(d.render_target_formats[i]);
  desc.DSVFormat = Native(d.depth_format);
  desc.SampleDesc = {d.samples, d.sample_quality};
  ID3D12PipelineState* state = nullptr;
  if (FAILED(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&state)))) return nullptr;
  return gfx::Ref<gfx::Pipeline>::Adopt(ToGfx(state));
}

gfx::Ref<gfx::Pipeline> Device::CreateComputePipeline(gfx::PipelineLayout* layout, gfx::ShaderCode cs) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = Native(layout);
  desc.CS = {cs.data, cs.size};
  ID3D12PipelineState* state = nullptr;
  if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&state)))) return nullptr;
  return gfx::Ref<gfx::Pipeline>::Adopt(ToGfx(state));
}

void Device::ReadDescriptorSizes() {
  for (uint32_t type = 0; type < 4; ++type) {
    descriptor_sizes_[type] =
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE(type));
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
  device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
  features_.stencil_reference_output = options.PSSpecifiedStencilRefSupported != FALSE;
  D3D12_FEATURE_DATA_D3D12_OPTIONS2 options2 = {};
  device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS2, &options2, sizeof(options2));
  features_.programmable_sample_positions =
      options2.ProgrammableSamplePositionsTier != D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED;
  D3D12_FEATURE_DATA_D3D12_OPTIONS8 options8 = {};
  features_.unaligned_block_textures =
      SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &options8, sizeof(options8))) &&
      options8.UnalignedBlockTexturesSupported;
  // Test aids (with FPK_WARP, whose device has both): =0 leaves the feature unused.
  if (const char* e = FM4_TEST_ENV("FM4_D3D12_STENCIL_EXPORT"); e && e[0] == '0') {
    features_.stencil_reference_output = false;
  }
  if (const char* e = FM4_TEST_ENV("FM4_D3D12_SAMPLE_POSITIONS"); e && e[0] == '0') {
    features_.programmable_sample_positions = false;
  }
}

gfx::Ref<gfx::DescriptorHeap> Device::CreateDescriptorHeap(gfx::DescriptorHeapType type,
                                                           uint32_t count, bool shader_visible) {
  const D3D12_DESCRIPTOR_HEAP_DESC desc = {
      D3D12_DESCRIPTOR_HEAP_TYPE(type), count,
      shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  ID3D12DescriptorHeap* heap = nullptr;
  if (FAILED(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)))) return nullptr;
  return gfx::Ref<gfx::DescriptorHeap>::Adopt(ToGfx(heap));
}

gfx::CpuDescriptor Device::CpuStart(gfx::DescriptorHeap* heap) {
  return ToGfx(Native(heap)->GetCPUDescriptorHandleForHeapStart());
}

gfx::GpuDescriptor Device::GpuStart(gfx::DescriptorHeap* heap) {
  return ToGfx(Native(heap)->GetGPUDescriptorHandleForHeapStart());
}

uint32_t Device::DescriptorSize(gfx::DescriptorHeapType type) {
  return descriptor_sizes_[uint32_t(type) & 3];
}

void Device::CreateShaderResourceView(gfx::Resource* resource, const gfx::ViewDesc* d,
                                      gfx::CpuDescriptor at) {
  if (!d) {
    device_->CreateShaderResourceView(Native(resource), nullptr, Native(at));
    return;
  }
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
  desc.Format = Native(d->format);
  desc.Shader4ComponentMapping = d->mapping;
  switch (d->dimension) {
    case gfx::ViewDimension::kBuffer:
      desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      desc.Buffer = {d->first_element, d->elements, d->stride,
                     d->raw ? D3D12_BUFFER_SRV_FLAG_RAW : D3D12_BUFFER_SRV_FLAG_NONE};
      break;
    case gfx::ViewDimension::kTexture2D:
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      desc.Texture2D = {d->first_mip, d->mip_levels, d->plane, 0.0f};
      break;
    case gfx::ViewDimension::kTexture2DArray:
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray = {d->first_mip, d->mip_levels, d->first_slice, d->slices, 0, 0.0f};
      break;
    case gfx::ViewDimension::kTexture2DMS:
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
      break;
    case gfx::ViewDimension::kTexture3D:
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
      desc.Texture3D = {d->first_mip, d->mip_levels, 0.0f};
      break;
    case gfx::ViewDimension::kTextureCube:
      desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
      desc.TextureCube = {d->first_mip, d->mip_levels, 0.0f};
      break;
  }
  device_->CreateShaderResourceView(Native(resource), &desc, Native(at));
}

void Device::CreateUnorderedAccessView(gfx::Resource* resource, const gfx::ViewDesc* d,
                                       gfx::CpuDescriptor at) {
  if (!d) {
    device_->CreateUnorderedAccessView(Native(resource), nullptr, nullptr, Native(at));
    return;
  }
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
  desc.Format = Native(d->format);
  switch (d->dimension) {
    case gfx::ViewDimension::kBuffer:
      desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      desc.Buffer = {d->first_element, d->elements, d->stride, 0,
                     d->raw ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE};
      break;
    case gfx::ViewDimension::kTexture2D:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      desc.Texture2D = {d->first_mip, 0};
      break;
    case gfx::ViewDimension::kTexture2DArray:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray = {d->first_mip, d->first_slice, d->slices, 0};
      break;
    case gfx::ViewDimension::kTexture3D:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
      desc.Texture3D = {d->first_mip, d->first_slice, d->slices};
      break;
    default:
      return;  // no such unordered access view
  }
  device_->CreateUnorderedAccessView(Native(resource), nullptr, &desc, Native(at));
}

void Device::CreateRenderTargetView(gfx::Resource* resource, const gfx::ViewDesc* d,
                                    gfx::CpuDescriptor at) {
  if (!d) {
    device_->CreateRenderTargetView(Native(resource), nullptr, Native(at));
    return;
  }
  D3D12_RENDER_TARGET_VIEW_DESC desc = {};
  desc.Format = Native(d->format);
  switch (d->dimension) {
    case gfx::ViewDimension::kTexture2D:
      desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
      desc.Texture2D = {d->first_mip, 0};
      break;
    case gfx::ViewDimension::kTexture2DArray:
      desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray = {d->first_mip, d->first_slice, d->slices, 0};
      break;
    case gfx::ViewDimension::kTexture2DMS:
      desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
      break;
    default:
      return;  // no such render target view
  }
  device_->CreateRenderTargetView(Native(resource), &desc, Native(at));
}

void Device::CreateDepthStencilView(gfx::Resource* resource, const gfx::ViewDesc* d,
                                    gfx::CpuDescriptor at) {
  if (!d) {
    device_->CreateDepthStencilView(Native(resource), nullptr, Native(at));
    return;
  }
  D3D12_DEPTH_STENCIL_VIEW_DESC desc = {};
  desc.Format = Native(d->format);
  switch (d->dimension) {
    case gfx::ViewDimension::kTexture2D:
      desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
      desc.Texture2D = {d->first_mip};
      break;
    case gfx::ViewDimension::kTexture2DMS:
      desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
      break;
    default:
      return;  // no such depth stencil view
  }
  device_->CreateDepthStencilView(Native(resource), &desc, Native(at));
}

void Device::CreateSampler(const gfx::SamplerDesc& desc, gfx::CpuDescriptor at) {
  device_->CreateSampler(Native(&desc), Native(at));
}

void Device::CreateConstantBufferView(gfx::GpuAddress address, uint32_t size, gfx::CpuDescriptor at) {
  const D3D12_CONSTANT_BUFFER_VIEW_DESC view = {address, size};
  device_->CreateConstantBufferView(&view, Native(at));
}

void Device::CopyDescriptors(uint32_t count, gfx::CpuDescriptor dest, gfx::CpuDescriptor source,
                             gfx::DescriptorHeapType type) {
  device_->CopyDescriptorsSimple(count, Native(dest), Native(source), D3D12_DESCRIPTOR_HEAP_TYPE(type));
}

void Device::CopyDescriptors(gfx::CpuDescriptor dest, uint32_t dest_size, uint32_t source_count,
                             const gfx::CpuDescriptor* sources, const uint32_t* source_sizes,
                             gfx::DescriptorHeapType type) {
  const D3D12_CPU_DESCRIPTOR_HANDLE dest_start = Native(dest);
  device_->CopyDescriptors(1, &dest_start, &dest_size, source_count, Native(sources),
                           reinterpret_cast<const UINT*>(source_sizes), D3D12_DESCRIPTOR_HEAP_TYPE(type));
}

gfx::Ref<gfx::CommandPool> Device::CreateCommandPool() {
  ID3D12CommandAllocator* allocator = nullptr;
  if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) {
    return nullptr;
  }
  return gfx::Ref<gfx::CommandPool>::Adopt(ToGfx(allocator));
}

std::unique_ptr<gfx::CommandSink> Device::CreateCommandSink(gfx::CommandPool* pool, gfx::Fence* fence) {
  ComPtr<ID3D12GraphicsCommandList> list;
  if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, Native(pool), nullptr,
                                        IID_PPV_ARGS(&list))) ||
      FAILED(list->Close())) {
    return nullptr;
  }
  return std::make_unique<ListSink>(list.Get(), queue_.Get(), NativeFence(fence));
}

}  // namespace renderer::d3d12
