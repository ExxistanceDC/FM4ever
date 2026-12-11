// Frame generation in races and replays and the latency setting (gpu\framegen.h).
// NVIDIA's guides followed: Streamline v2.14.1's (frame generation),
// ProgrammingGuideManualHooking.md (the swap chain through Streamline's proxy factory, the device
// set by hand) and ProgrammingGuideReflex.md / ProgrammingGuidePCL.md (Reflex and the markers).
//
// The frame's path: the game thread simulates game step N (Reflex's sleep and the simulation markers,
// game\loop_rate.cpp), the GPU thread executes it (the render-submit start marker at its first draw,
// this file's observer), the native renderer makes its inputs at the swap (SetInputs: depth, motion
// vectors, camera, the HUD-less copy beside the frame, renderer\exec\framegen_passes.cpp) and the
// presenter paints and presents it (the hook below: the common constants and the tags for step N,
// DLSS frame generation's options, the present markers). Generated frames are presented by
// Streamline's own queue and pacer, between the real ones.
#include "gpu/framegen.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include <intrin.h>
#include <wrl/client.h>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/interfaces/gpu_observer.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/d3d12/d3d12_presenter.h>

#include "exec/framegen.h"
#include "app/dev_tools.h"
#include "app/user_settings.h"
#include "game/loop_rate.h"
#include "gpu/frame_timing.h"
#include "gpu/framegen_fsr.h"
#include "gpu/streamline.h"
#include "gpu/vrr_status.h"
#include "app/path_text.h"
#if FM4EVER_DEV_TOOLS
#include <cstdio>
#include <filesystem>
#include <vector>

#include "app/install_paths.h"
#endif

REXCVAR_DEFINE_BOOL(fm4_frame_generation, false, "FM4",
                    "PC GRAPHICS > FRAME GENERATION: generated frames between the game's in "
                    "races and replays - NVIDIA DLSS frame generation while UPSCALING is NVIDIA DLSS, with "
                    "the player's NVIDIA files (FM4ever Setup). false: the Xbox 360's frames");
REXCVAR_DECLARE(int32_t, fm4_low_latency);  // PC GRAPHICS > LOW LATENCY (gpu\low_latency.cpp)
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_framegen_multiplier, 2, "FM4",
                     "Test aid: frames shown per frame drawn with frame generation (2-6, up to "
                     "what the GPU can)")
    .range(2, 6);
REXCVAR_DEFINE_BOOL(fm4_framegen_dynamic, false, "FM4",
                    "Test aid: DLSS's dynamic frame generation to the display's refresh rate "
                    "instead of a fixed multiplier (where the GPU supports it)");
REXCVAR_DEFINE_BOOL(fm4_debug_framegen_app_vsync, false, "FM4",
                    "Test aid: frame generation keeps the game's own VSync wait under G-SYNC too "
                    "(as first built; the shown frames then held to a fraction of the refresh) "
                    "instead of G-SYNC with Reflex's limit");
REXCVAR_DEFINE_BOOL(fm4_debug_framegen_log, false, "FM4",
                    "Test aid: frame generation's state every second in the log");
REXCVAR_DEFINE_INT32(fm4_debug_framegen_dump, 0, "FM4",
                     "Test aid: the inputs of every Nth frame tagged for frame "
                     "generation, 8 times (depth, motion vectors, the HUD-less "
                     "picture, the constants), into the logs folder as "
                     "framegen<k>-*.bin / framegen<k>.txt; 0 none");
REXCVAR_DECLARE(std::string, log_file);
#endif
REXCVAR_DECLARE(int32_t, fm4_renderer_upscaler);  // gpu\shadow_capture.cpp
REXCVAR_DECLARE(bool, d3d12_present_vsync);       // PC DISPLAY > VSYNC (SDK presenter)
REXCVAR_DECLARE(int32_t, fm4_frame_rate);         // PC DISPLAY > FRAME RATE (gpu\render_rate.cpp)
REXCVAR_DEFINE_BOOL(fm4_present_interval_match, true, "FM4",
                    "With VSYNC ON and the display's refresh rate a whole multiple (2-4) of the "
                    "game's frame rate (60 on 120 Hz, 30 on 120 Hz, 120 on 240 Hz), each frame is "
                    "presented with that sync interval, so it stays on screen for the same number of "
                    "refreshes (the driver's 1/2 Refresh Rate V-Sync does the same). Not "
                    "with FRAME RATE UNLIMITED or frame generation. false: sync interval 1, as before");
REXCVAR_DEFINE_BOOL(fm4_present_phase_lock, true, "FM4",
                    "With fm4_present_interval_match's sync interval in use, each frame's present "
                    "waits for the middle of a refresh of the display's vblank grid, every frame "
                    "the same number of refreshes after the last, so no present lands on a vblank "
                    "and slips a refresh. The game's frames and timing are unchanged; up to about "
                    "a refresh and a half of added latency. false: presented when drawn");
FM4_DEV_CVAR_BOOL(fm4_debug_window_topmost, false, "FM4",
                  "Test aid: the game's window stays above other windows (not activated), so its "
                  "frames reach the display on their own and [flips] gets frame statistics");
FM4_DEV_CVAR_BOOL(fm4_debug_present_wait_gpu, false, "FM4",
                  "Test aid: fm4_present_phase_lock also waits for the frame's GPU work before the "
                  "call");
FM4_DEV_CVAR_DOUBLE(fm4_debug_present_phase, 0.5, "FM4",
                    "Test aid: where in a refresh fm4_present_phase_lock calls Present (0 = at a "
                    "vblank, 0.5 = the middle)");
// [flips]: how many refreshes each presented frame stayed on screen. Developer tool.
FM4_DEV_CVAR_INT32(fm4_flips_report_seconds, 0, "FM4",
                   "Log every N seconds how many refreshes each frame presented stayed on screen "
                   "(1 / 2 / 3 / 4+, from the swap chain's frame statistics), frames never shown, "
                   "the sync interval, the display's refresh and VRR (Direct3D 12; 0 = off)");

namespace fm4::framegen {

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<bool> g_dlss_available{false};
bool g_fsr_available = false;  // FSR frame generation's files next to the exe (Install)
// Which frame generation is on the swap chain now (made with it): NVIDIA's DLSS or AMD's FSR.
enum class Backend : int { kNone, kDlss, kFsr };
std::atomic<Backend> g_backend{Backend::kNone};
std::atomic<bool> g_loaded{false};  // either (g_backend != kNone)
// Frame generation is wanted but could not start (StartFailed: the settings page says so).
std::atomic<bool> g_start_failed{false};
std::atomic<bool> g_recreation_requested{false};
std::atomic<double> g_shown_fps{0.0};
// Images sent to the display (every present, and each frame generated after it) and the generated
// ones among them, since start (the benchmark's window).
std::atomic<uint64_t> g_images_total{0};
std::atomic<uint64_t> g_generated_total{0};

// The latest frame's inputs, races and replays (GPU thread writes them at the swap, the present
// reads them).
std::mutex g_inputs_mutex;
renderer::exec::FrameGenInputs g_inputs;
uint64_t g_inputs_frame = 0;

int LowLatencySetting() { return std::clamp(REXCVAR_GET(fm4_low_latency), 0, 2); }

// NVIDIA's frame generation may run: its plugin can run here, or it is there and not tried yet (the
// game started without it: the swap chain made for it loads it).
bool DlssFrameGenPossible() {
  if (!streamline::Loaded()) return false;
  const streamline::FrameGenSupport support = streamline::FrameGen();
  return support.plugin && (support.supported || !support.tried);
}

// FRAME GENERATION's conditions: the setting and the upscaler's own frame generation able to run
// here - NVIDIA's with DLSS upscaling (the renderer has DLSS; the UPSCALING row's DLSS choice),
// AMD's with FSR.
Backend WantedBackend() {
  if (!REXCVAR_GET(fm4_frame_generation)) return Backend::kNone;
  const int32_t upscaler = REXCVAR_GET(fm4_renderer_upscaler);
  if (upscaler == 2 && g_dlss_available.load() && DlssFrameGenPossible()) return Backend::kDlss;
  if (upscaler == 1 && g_fsr_available) return Backend::kFsr;
  return Backend::kNone;
}

const char* BackendName(Backend b) {
  return b == Backend::kDlss ? "DLSS frame generation" : b == Backend::kFsr ? "FSR frame generation" : "none";
}

#if FM4EVER_DEV_TOOLS
// fm4_debug_framegen_dump: a texture's first subresource read back through `queue` (waited for),
// rows packed. False when anything fails.
bool ReadTexture(ID3D12CommandQueue* queue, ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                 std::vector<uint8_t>* out, uint32_t* row_bytes, uint32_t* height) {
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D12Device> device;
  if (!queue || !texture || FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return false;
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  UINT rows = 0;
  UINT64 row_size = 0, total = 0;
  device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &row_size, &total);
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC buffer_desc = {};
  buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  buffer_desc.Width = total;
  buffer_desc.Height = 1;
  buffer_desc.DepthOrArraySize = 1;
  buffer_desc.MipLevels = 1;
  buffer_desc.SampleDesc.Count = 1;
  buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> buffer;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&buffer))) ||
      FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
      FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&list))) ||
      FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
    return false;
  }
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = texture;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = state;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  list->ResourceBarrier(1, &barrier);
  D3D12_TEXTURE_COPY_LOCATION to = {buffer.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  to.PlacedFootprint = footprint;
  D3D12_TEXTURE_COPY_LOCATION from = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  from.SubresourceIndex = 0;
  list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  list->ResourceBarrier(1, &barrier);
  if (FAILED(list->Close())) return false;
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  if (FAILED(queue->Signal(fence.Get(), 1))) return false;
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  fence->SetEventOnCompletion(1, event);
  WaitForSingleObject(event, 5000);
  CloseHandle(event);
  if (fence->GetCompletedValue() < 1) return false;
  uint8_t* mapped = nullptr;
  if (FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return false;
  out->resize(size_t(row_size) * rows);
  for (UINT r = 0; r < rows; ++r) {
    std::memcpy(out->data() + size_t(r) * row_size, mapped + footprint.Offset + size_t(r) * footprint.Footprint.RowPitch,
                size_t(row_size));
  }
  buffer->Unmap(0, nullptr);
  *row_bytes = uint32_t(row_size);
  *height = rows;
  return true;
}
#endif

// The refresh rate of the display the game is on (Windows' current mode; 0 when unknown).
double DisplayRefresh() {
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  const std::wstring name = fm4::settings::GameDisplayName();
  if (EnumDisplaySettingsW(name.empty() ? nullptr : name.c_str(), ENUM_CURRENT_SETTINGS, &mode) &&
      mode.dmDisplayFrequency > 1) {
    return double(mode.dmDisplayFrequency);
  }
  return 0.0;
}

// The exact refresh rate of the game's display: Windows' fraction for the mode
// (QueryDisplayConfig), so 119.88 and 120 are told apart; 0 when the display is not found.
double QueryExactRefresh() {
  const std::wstring device = fm4::settings::GameDisplayName();
  UINT32 paths = 0, modes = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 0.0;
  std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
  std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) !=
      ERROR_SUCCESS) {
    return 0.0;
  }
  for (UINT32 i = 0; i < paths; ++i) {
    const DISPLAYCONFIG_RATIONAL r = path[i].targetInfo.refreshRate;
    if (!r.Denominator || !r.Numerator) continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path[i].sourceInfo.adapterId;
    source.header.id = path[i].sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && device == source.viewGdiDeviceName) {
      return double(r.Numerator) / double(r.Denominator);
    }
  }
  return 0.0;
}

// QueryExactRefresh every 2 s on a thread of its own while asked for (a display query can take
// milliseconds; the present path only reads the latest): a window moved to another display, or a
// display's mode changed, is seen within 2 s. Started on first use, stopped and joined at exit.
class RefreshWatch {
 public:
  RefreshWatch() : thread_([this](std::stop_token stop) { Run(stop); }) {}
  double Hz() {
    asked_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    return hz_.load(std::memory_order_relaxed);
  }

 private:
  void Run(std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      const Clock::duration since =
          Clock::now().time_since_epoch() - Clock::duration(asked_.load(std::memory_order_relaxed));
      if (since < std::chrono::seconds(4)) hz_.store(QueryExactRefresh(), std::memory_order_relaxed);
      wake.wait_for(lock, stop, std::chrono::seconds(2), [] { return false; });
    }
  }

  std::atomic<double> hz_{0.0};
  std::atomic<int64_t> asked_{Clock::now().time_since_epoch().count()};
  std::jthread thread_;  // last: starts once the members above exist; joined first
};

double ExactRefresh() {
  static RefreshWatch watch;
  return watch.Hz();
}

// The sync interval that holds every frame for the same number of refreshes: the
// refresh over the frame rate when it is a whole number from 2 to 4 (DXGI's largest interval)
// within 0.5 % (60 on 119.88 / 120 / 180 / 240 Hz, 30 on 60 / 90 / 120 Hz, 120 on 240 Hz), else 1.
uint32_t MatchedInterval(double refresh_hz, double frame_hz) {
  if (refresh_hz <= 0.0 || frame_hz <= 0.0) return 1;
  const double n = std::round(refresh_hz / frame_hz);
  if (n < 2.0 || n > 4.0 || std::abs(refresh_hz - n * frame_hz) > 0.005 * refresh_hz) return 1;
  return uint32_t(n);
}

int64_t QpcNow() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}
double QpcPerMs() {
  static const double per_ms = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(f.QuadPart) / 1000.0;
  }();
  return per_ms;
}
[[maybe_unused]] double QpcMs(int64_t ticks) { return double(ticks) / QpcPerMs(); }

// The display's vblank grid: a thread of its own waits for each vblank of the game's
// display (IDXGIOutput::WaitForVBlank on the output named GameDisplayName, looked up again every
// 2 s: a window moved to another display follows) and fits the grid to the times it wakes - the
// period from the vblanks of the last ~2 s, the phase from their earliest wake (a wake is only ever
// late). Runs while asked (the present path asks at every phase-locked present), else idles.
class VblankClock {
 public:
  struct Grid {
    double origin = 0.0;  // QPC of a vblank
    double period = 0.0;  // QPC ticks between vblanks; 0 = no grid
    int64_t newest = 0;   // QPC of the newest vblank seen
  };

  VblankClock() : thread_([this](std::stop_token stop) { Run(stop); }) {}

  Grid Get() {
    asked_.store(QpcNow(), std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    return grid_;
  }

 private:
  static constexpr int kRing = 256;

  void Run(std::stop_token stop) {
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    std::wstring output_name;
    double nominal = 0.0;  // ticks, from the display's mode
    int64_t found_at = 0;
    while (!stop.stop_requested()) {
      const int64_t now = QpcNow();
      if (now - asked_.load(std::memory_order_relaxed) > int64_t(QpcPerMs() * 2000.0)) {
        output.Reset();
        Reset();
        Sleep(100);
        continue;
      }
      if (!output || now - found_at > int64_t(QpcPerMs() * 2000.0)) {
        found_at = now;
        const std::wstring name = fm4::settings::GameDisplayName();
        const double hz = QueryExactRefresh();
        const double ticks = hz > 1.0 ? QpcPerMs() * 1000.0 / hz : 0.0;
        if (!output || name != output_name || std::abs(ticks - nominal) > 0.005 * nominal) {
          output = FindOutput(name);
          output_name = name;
          nominal = ticks;
          Reset();
        }
      }
      if (!output || nominal <= 0.0) {
        Sleep(100);
        continue;
      }
      if (FAILED(output->WaitForVBlank())) {
        output.Reset();
        Sleep(100);
        continue;
      }
      Add(QpcNow(), nominal);
    }
  }

  static Microsoft::WRL::ComPtr<IDXGIOutput> FindOutput(const std::wstring& name) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      Microsoft::WRL::ComPtr<IDXGIOutput> output;
      for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc = {};
        if (SUCCEEDED(output->GetDesc(&desc)) && name == desc.DeviceName) return output;
      }
    }
    return nullptr;
  }

  void Reset() {
    count_ = 0;
    grid_period_ = 0.0;
    std::lock_guard lock(mutex_);
    grid_ = {};
  }

  // A vblank woken for at `t`: its index from the last one's (a missed wake counts its vblanks).
  void Add(int64_t t, double nominal) {
    int64_t index = 0;
    if (count_) {
      const int64_t last = (count_ - 1) % kRing;
      const double period = grid_period_ > 0.0 ? grid_period_ : nominal;
      index = index_[last] + std::max<int64_t>(1, std::llround(double(t - time_[last]) / period));
    }
    time_[count_ % kRing] = t;
    index_[count_ % kRing] = index;
    ++count_;
    if (count_ < 16) return;
    const int64_t n = std::min<int64_t>(count_, kRing);
    const int64_t newest = (count_ - 1) % kRing, oldest = (count_ - n) % kRing;
    // The period: over the window once it is long, the display mode's until then.
    double period = nominal;
    if (n >= 120 && index_[newest] > index_[oldest]) {
      period = double(time_[newest] - time_[oldest]) / double(index_[newest] - index_[oldest]);
      if (std::abs(period - nominal) > 0.01 * nominal) period = nominal;  // a hiccup in the window
    }
    grid_period_ = period;
    double phase = 1e300;
    for (int64_t k = 0; k < n; ++k) {
      const int64_t i = (count_ - 1 - k) % kRing;
      phase = std::min(phase, double(time_[i]) - double(index_[i]) * period);
    }
    std::lock_guard lock(mutex_);
    grid_ = {phase, period, t};
  }

  std::mutex mutex_;  // grid_
  Grid grid_;
  std::atomic<int64_t> asked_{0};
  // The thread's own.
  int64_t time_[kRing] = {}, index_[kRing] = {};
  int64_t count_ = 0;
  double grid_period_ = 0.0;
  std::jthread thread_;  // last: starts once the members above exist; joined first
};

VblankClock::Grid DisplayGrid() {
  static VblankClock clock;
  return clock.Get();
}

// Waits until QPC `until`: a high-resolution timer to about half a millisecond before, then spins.
void WaitUntilQpc(int64_t until) {
  static thread_local HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  const int64_t early = int64_t(QpcPerMs() * 0.5);
  int64_t now = QpcNow();
  if (until - now > early && timer) {
    LARGE_INTEGER due;
    due.QuadPart = -int64_t(double(until - early - now) / QpcPerMs() * 10000.0);
    if (due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer, 100);
    }
  }
  while (QpcNow() < until) _mm_pause();
}

#if FM4EVER_DEV_TOOLS

// fm4_flips_report_seconds: what the display did with each present. A thread of its
// own asks the swap chain's frame statistics every millisecond - the last present shown
// (PresentCount, the same numbering as GetLastPresentCount) and the refresh it went up at
// (PresentRefreshCount) - so every flip is seen on its own (two flips are a refresh apart). A frame's
// time on screen is the refreshes until the next one shown; presents skipped by PresentCount were
// never shown. The present path only adds to counters; the thread holds the swap chain only between
// AfterSwapChainChange and the next change, so a resize or a new swap chain never waits on it longer
// than one statistics call.
class FlipWatch {
 public:
  void Attach(IDXGISwapChain* swap_chain) {
    std::lock_guard lock(mutex_);
    chain_ = swap_chain;
    media_.Reset();
    if (swap_chain) swap_chain->QueryInterface(IID_PPV_ARGS(&media_));
    if (swap_chain) {
      REXLOG_INFO("[flips] watching the swap chain's frame statistics{}",
                  media_ ? "" : " (it does not say how presents reach the display: no IDXGISwapChainMedia)");
    }
    attached_.store(swap_chain != nullptr, std::memory_order_relaxed);
    restart_ = true;
    if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
  }
  void Detach() {
    std::lock_guard lock(mutex_);
    media_.Reset();
    chain_.Reset();
    attached_.store(false, std::memory_order_relaxed);
  }
  // Before the presenter goes (the watchers it asks are statics that exit destroys).
  void Stop() {
    Detach();
    if (thread_.joinable()) {
      thread_.request_stop();
      thread_.join();
    }
  }
  bool Attached() const { return attached_.load(std::memory_order_relaxed); }

  // The present path: the time inside Present, the sync interval used, whether UI was drawn over it.
  // Before a present (its paint already on `queue`): a fence value after the frame's GPU work, so
  // the poll can time when the frame was ready. Returns the value (0 none).
  uint64_t SignalReady(ID3D12CommandQueue* queue) {
    std::lock_guard lock(mutex_);
    if (!queue) return 0;
    if (queue != fence_queue_) {
      fence_.Reset();
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) ||
          FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
        fence_.Reset();
      }
      fence_queue_ = queue;
      fence_value_ = 0;
      fence_seen_ = 0;
    }
    if (!fence_ || FAILED(queue->Signal(fence_.Get(), fence_value_ + 1))) return 0;
    return ++fence_value_;
  }

  void NotePresent(int64_t call_ticks, uint32_t interval, bool ui, UINT present_id, int64_t call_qpc,
                   uint64_t ready_value) {
    if (present_id) {
      call_id_[present_id % kCalls].store(present_id, std::memory_order_relaxed);
      call_qpc_[present_id % kCalls].store(call_qpc, std::memory_order_relaxed);
      ready_value_[present_id % kCalls].store(ready_value, std::memory_order_relaxed);
    }
    if (ui) {
      ui_presents_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    StoreMax(present_ticks_max_, call_ticks);
    StoreMax(interval_max_, int64_t(interval));
    int64_t low = interval_min_.load(std::memory_order_relaxed);
    while (int64_t(interval) < low &&
           !interval_min_.compare_exchange_weak(low, int64_t(interval), std::memory_order_relaxed)) {
    }
  }

  // The phase lock (Hook::LockPhase): how long a present waited, and its re-anchors.
  void NoteLock(int64_t wait_ticks, int late, int early) {
    locked_.fetch_add(1, std::memory_order_relaxed);
    wait_sum_.fetch_add(wait_ticks, std::memory_order_relaxed);
    StoreMax(wait_max_, wait_ticks);
    if (late) late_.fetch_add(late, std::memory_order_relaxed);
    if (early) early_.fetch_add(early, std::memory_order_relaxed);
  }

 private:
  static constexpr UINT kCalls = 512;

  static void StoreMax(std::atomic<int64_t>& to, int64_t v) {
    int64_t now = to.load(std::memory_order_relaxed);
    while (v > now && !to.compare_exchange_weak(now, v, std::memory_order_relaxed)) {
    }
  }

  void Run(std::stop_token stop) {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    auto wait_ms = [&](int ms) {
      LARGE_INTEGER due;
      due.QuadPart = -int64_t(ms) * 10000;
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, 1000);
      } else {
        Sleep(DWORD(ms));
      }
    };
    while (!stop.stop_requested()) {
      const int32_t seconds = REXCVAR_GET(fm4_flips_report_seconds);
      if (seconds <= 0) {
        window_start_ = 0;
        wait_ms(250);
        continue;
      }
      const int64_t now = QpcNow();
      if (!window_start_) StartWindow(now);
      if (now - side_asked_ >= QpcTicksPerMs() * 500) {
        // Keeps both watchers reading (each reads only while asked).
        side_asked_ = now;
        refresh_hz_ = ExactRefresh();
        vrr_ = fm4::gpu::CurrentVrrState();
      }
      const bool unavailable = !Poll();
      if (QpcMs(now - window_start_) >= seconds * 1000.0) {
        Report(now);
        StartWindow(now);
      }
      wait_ms(unavailable ? 100 : 1);
    }
    if (timer) CloseHandle(timer);
  }

  static double QpcTicksPerMs() { return 1.0 / QpcMs(1); }

  // One statistics call; false while the statistics are unavailable.
  bool Poll() {
    const int64_t before = QpcNow();
    // DXGI_FRAME_STATISTICS_MEDIA starts with DXGI_FRAME_STATISTICS's fields and adds how the
    // present reached the display (composed by the desktop, an overlay plane, or flipped on its own).
    DXGI_FRAME_STATISTICS_MEDIA stats = {};
    stats.CompositionMode = DXGI_FRAME_PRESENTATION_MODE(-1);
    UINT last_present = 0;
    HRESULT hr = E_FAIL;
    bool attached = false;
    {
      std::lock_guard lock(mutex_);
      if (restart_) {
        restart_ = false;
        last_id_ = 0;
        unavailable_logged_ = false;
        dumped_ = false;
      }
      if (chain_) {
        attached = true;
        if (media_) {
          hr = media_->GetFrameStatisticsMedia(&stats);
        } else {
          DXGI_FRAME_STATISTICS plain = {};
          hr = chain_->GetFrameStatistics(&plain);
          stats.PresentCount = plain.PresentCount;
          stats.PresentRefreshCount = plain.PresentRefreshCount;
          stats.SyncRefreshCount = plain.SyncRefreshCount;
          stats.SyncQPCTime = plain.SyncQPCTime;
          stats.SyncGPUTime = plain.SyncGPUTime;
        }
        if (SUCCEEDED(hr)) chain_->GetLastPresentCount(&last_present);
      }
      // The frames whose GPU work finished since the last poll (to within a poll).
      if (fence_) {
        const uint64_t done = fence_->GetCompletedValue();
        if (done != UINT64_MAX) {
          const int64_t at = QpcNow();
          for (uint64_t v = std::max(fence_seen_ + 1, done > kCalls ? done - kCalls + 1 : 1); v <= done; ++v) {
            ready_tag_[v % kCalls] = v;
            ready_qpc_[v % kCalls] = at;
          }
          fence_seen_ = std::max(fence_seen_, done);
        }
      }
    }
    if (SUCCEEDED(hr) && attached && !stats.PresentCount && !stats.SyncRefreshCount) {
      ++empty_polls_;
    } else if (SUCCEEDED(hr) && attached) {
      const int mode = int(stats.CompositionMode);
      ++modes_[mode >= 0 && mode <= 3 ? mode : 4];
      // The first statistics of a swap chain with something in them, as they came (the fields'
      // meaning differs between Windows' present paths).
      if (!dumped_ && (stats.PresentCount || stats.SyncRefreshCount)) {
        dumped_ = true;
        REXLOG_INFO("[flips] first statistics: PresentCount {} PresentRefreshCount {} SyncRefreshCount {} "
                    "SyncQPCTime {} CompositionMode {} (0 composed, 1 overlay, 2 own flip, 3 failed); "
                    "GetLastPresentCount {}",
                    stats.PresentCount, stats.PresentRefreshCount, stats.SyncRefreshCount,
                    stats.SyncQPCTime.QuadPart, mode, last_present);
      }
    }
    const int64_t after = QpcNow();
    const int64_t gap = last_poll_ ? after - last_poll_ : 0;
    last_poll_ = after;
    if (!attached) {
      last_id_ = 0;
      return true;
    }
    poll_ticks_max_ = std::max(poll_ticks_max_, after - before);
    if (hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
      // The statistics started over (a mode change, the window's present path changed).
      ++disjoint_;
      last_id_ = 0;
      return true;
    }
    if (FAILED(hr)) {
      ++unavailable_polls_;
      last_id_ = 0;
      if (!unavailable_logged_) {
        unavailable_logged_ = true;
        REXLOG_INFO("[flips] frame statistics unavailable ({:08X}); asked again every 100 ms, "
                    "logged once", uint32_t(hr));
      }
      return false;
    }
    if (!stats.PresentCount) return true;  // nothing shown yet
    if (last_present >= stats.PresentCount) {
      queue_max_ = std::max<uint32_t>(queue_max_, last_present - stats.PresentCount);
    }
    if (stats.PresentCount == last_id_) return true;
    // A poll later than most of a refresh after the last could have missed a flip: the frames
    // since are not told apart.
    const double period_ms = refresh_hz_ > 1.0 ? 1000.0 / refresh_hz_ : 8.3;
    const bool late = QpcMs(gap) > std::min(6.0, 0.8 * period_ms);
    if (last_id_ && stats.PresentCount > last_id_) {
      const uint32_t skipped = stats.PresentCount - last_id_ - 1;
      if (late && skipped) {
        unresolved_ += skipped + 1;
      } else {
        dropped_ += skipped;
        const int64_t refreshes = int64_t(stats.PresentRefreshCount) - int64_t(last_refresh_);
        ++held_[std::clamp<int64_t>(refreshes, 0, 4)];
        const double ms = QpcMs(after - last_seen_);
        held_ms_min_ = std::min(held_ms_min_, ms);
        held_ms_max_ = std::max(held_ms_max_, ms);
        held_ms_sum_ += ms;
      }
    } else if (last_id_) {
      ++disjoint_;  // the numbering went back
    }
    // The newly shown present's call to its flip: the flip's time from the sampled vblank's
    // (SyncQPCTime at SyncRefreshCount) less the refreshes since it went up.
    const UINT id = stats.PresentCount;
    if (call_id_[id % kCalls].load(std::memory_order_relaxed) == id && refresh_hz_ > 1.0 &&
        stats.SyncQPCTime.QuadPart && stats.SyncRefreshCount >= stats.PresentRefreshCount) {
      const double flip = double(stats.SyncQPCTime.QuadPart) -
                          double(stats.SyncRefreshCount - stats.PresentRefreshCount) * QpcPerMs() * 1000.0 /
                              refresh_hz_;
      const double call = double(call_qpc_[id % kCalls].load(std::memory_order_relaxed));
      const double ms = (flip - call) / QpcPerMs();
      if (ms > -50.0 && ms < 200.0) {
        latency_min_ = std::min(latency_min_, ms);
        latency_max_ = std::max(latency_max_, ms);
        latency_sum_ += ms;
        ++latency_n_;
        // When the frame's GPU work finished, against its call and its flip: which one the flip
        // counts its refreshes from.
        const uint64_t v = ready_value_[id % kCalls].load(std::memory_order_relaxed);
        std::lock_guard lock(mutex_);
        if (v && ready_tag_[v % kCalls] == v) {
          const double ready = double(ready_qpc_[v % kCalls]);
          const double after_call = (ready - call) / QpcPerMs();
          const double period_ms = 1000.0 / refresh_hz_;
          const bool slipped = ms > 2.0 * period_ms + 1.0;  // later than 1.5 refreshes + jitter (interval 2)
          ReadyStat& s = slipped ? ready_slipped_ : ready_normal_;
          s.n += 1;
          s.sum += after_call;
          s.max = std::max(s.max, after_call);
          s.min = std::min(s.min, after_call);
          const double from_last = (flip - std::max(call, ready)) / QpcPerMs() / period_ms;
          ++flip_after_[from_last < 1.0 ? 0 : from_last < 2.0 ? 1 : 2];
        }
      }
    }
    last_id_ = stats.PresentCount;
    last_refresh_ = stats.PresentRefreshCount;
    last_seen_ = after;
    return true;
  }

  void StartWindow(int64_t now) {
    window_start_ = now;
    for (uint64_t& h : held_) h = 0;
    dropped_ = unresolved_ = disjoint_ = unavailable_polls_ = empty_polls_ = 0;
    for (uint64_t& m : modes_) m = 0;
    queue_max_ = 0;
    poll_ticks_max_ = 0;
    held_ms_min_ = 1e9;
    held_ms_max_ = held_ms_sum_ = 0.0;
    present_ticks_max_.store(0, std::memory_order_relaxed);
    interval_min_.store(INT64_MAX, std::memory_order_relaxed);
    interval_max_.store(-1, std::memory_order_relaxed);
    ui_presents_.store(0, std::memory_order_relaxed);
    latency_min_ = 1e9;
    latency_max_ = latency_sum_ = 0.0;
    latency_n_ = 0;
    ready_normal_ = ready_slipped_ = {};
    flip_after_[0] = flip_after_[1] = flip_after_[2] = 0;
    locked_.store(0, std::memory_order_relaxed);
    wait_sum_.store(0, std::memory_order_relaxed);
    wait_max_.store(0, std::memory_order_relaxed);
    late_.store(0, std::memory_order_relaxed);
    early_.store(0, std::memory_order_relaxed);
  }

  // The phase lock's part of the line, and the present-to-flip latency.
  std::string LockText() const {
    std::string text;
    if (latency_n_) {
      text += fmt::format("; Present() to flip {:.1f}-{:.1f} ms, mean {:.1f}", latency_min_, latency_max_,
                          latency_sum_ / double(latency_n_));
    }
    auto ready = [](const ReadyStat& s) {
      return s.n ? fmt::format("{} frames {:.1f} to {:.1f}, mean {:.1f}", s.n, s.min, s.max, s.sum / double(s.n))
                 : std::string("none");
    };
    if (ready_normal_.n || ready_slipped_.n) {
      text += fmt::format("; GPU done after Present() (ms): on time {}; a refresh late {}; flip after the later "
                          "of the two <1 / 1-2 / 2+ refreshes: {} / {} / {}",
                          ready(ready_normal_), ready(ready_slipped_), flip_after_[0], flip_after_[1],
                          flip_after_[2]);
    }
    const uint64_t locked = locked_.load(std::memory_order_relaxed);
    if (locked) {
      text += fmt::format("; phase lock: {} presents waited {:.2f} ms on average, at most {:.2f}; "
                          "re-anchored {} later, {} earlier",
                          locked, QpcMs(wait_sum_.load(std::memory_order_relaxed)) / double(locked),
                          QpcMs(wait_max_.load(std::memory_order_relaxed)),
                          late_.load(std::memory_order_relaxed), early_.load(std::memory_order_relaxed));
    } else {
      text += "; phase lock off";
    }
    return text;
  }

  void Report(int64_t now) {
    const uint64_t shown = held_[0] + held_[1] + held_[2] + held_[3] + held_[4];
    const int64_t low = interval_min_.load(std::memory_order_relaxed);
    const int64_t high = interval_max_.load(std::memory_order_relaxed);
    const std::string interval = high < 0      ? std::string("none")
                                 : low == high ? fmt::format("{}", high)
                                               : fmt::format("{}-{}", low, high);
    const char* vrr = vrr_ == fm4::gpu::VrrState::kOn            ? "VRR on"
                      : vrr_ == fm4::gpu::VrrState::kOff         ? "VRR off"
                      : vrr_ == fm4::gpu::VrrState::kUnsupported ? "no VRR"
                                                                 : "VRR unknown";
    // How the presents reached the display over the window (the statistics' share of each).
    const uint64_t asked = modes_[0] + modes_[1] + modes_[2] + modes_[3] + modes_[4];
    std::string path;
    const char* names[5] = {"composed by the desktop", "overlay plane", "own flip", "composition failed",
                            "path not said"};
    for (int i = 0; i < 5; ++i) {
      if (!modes_[i]) continue;
      path += fmt::format("{}{} {:.0f} %", path.empty() ? "" : ", ", names[i],
                          100.0 * double(modes_[i]) / double(asked));
    }
    if (path.empty()) path = "no statistics";
    if (!shown && unavailable_polls_) {
      REXLOG_INFO("[flips] {:.1f} s: frame statistics unavailable; sync interval {}, display {:.3f} Hz, {}",
                  QpcMs(now - window_start_) / 1000.0, interval, refresh_hz_, vrr);
      return;
    }
    if (!shown) {
      // Measured: with other windows over the game's (windowed and
      // borderless), the statistics stayed empty the whole run - Windows reports presents only
      // while the game's frames reach the display on their own (in front, nothing over them).
      REXLOG_INFO("[flips] {:.1f} s: no presents reported shown ({}{}; Windows reports none while the "
                  "desktop composes the game's window, e.g. with another window over it); sync interval "
                  "{}, display {:.3f} Hz, {}; {} UI paints",
                  QpcMs(now - window_start_) / 1000.0, path,
                  empty_polls_ ? fmt::format(", {} empty", empty_polls_) : std::string(), interval,
                  refresh_hz_, vrr, ui_presents_.load(std::memory_order_relaxed));
      return;
    }
    REXLOG_INFO("[flips] {:.1f} s: {} frames shown, held 1 / 2 / 3 / 4+ refreshes: {} / {} / {} / {} "
                "({} under one); {} never shown, {} not told apart, {} restarts; on screen {:.1f}-{:.1f} "
                "ms, mean {:.2f}; sync interval {}, display {:.3f} Hz, {}{}; queue up to {}; Present() "
                "up to {:.2f} ms, statistics call up to {:.2f} ms; {} UI paints{}",
                QpcMs(now - window_start_) / 1000.0, shown, held_[1], held_[2], held_[3], held_[4],
                held_[0], dropped_, unresolved_, disjoint_, held_ms_min_, held_ms_max_,
                held_ms_sum_ / double(shown), interval, refresh_hz_, vrr,
                modes_[4] == asked ? std::string() : "; " + path, queue_max_,
                QpcMs(present_ticks_max_.load(std::memory_order_relaxed)), QpcMs(poll_ticks_max_),
                ui_presents_.load(std::memory_order_relaxed), LockText());
  }

  std::mutex mutex_;  // chain_, media_, restart_
  Microsoft::WRL::ComPtr<IDXGISwapChain> chain_;
  Microsoft::WRL::ComPtr<IDXGISwapChainMedia> media_;  // the same swap chain, where it offers it
  bool restart_ = false;
  bool unavailable_logged_ = false, dumped_ = false;
  uint64_t modes_[5] = {};  // statistics by CompositionMode: composed, overlay, own flip, failed, other
  std::atomic<bool> attached_{false};
  // The present path's (any thread).
  std::atomic<int64_t> present_ticks_max_{0}, interval_min_{INT64_MAX}, interval_max_{-1};
  std::atomic<uint64_t> ui_presents_{0};
  // The thread's own.
  int64_t window_start_ = 0, last_poll_ = 0, last_seen_ = 0, side_asked_ = 0, poll_ticks_max_ = 0;
  double refresh_hz_ = 0.0;
  fm4::gpu::VrrState vrr_ = fm4::gpu::VrrState::kUnknown;
  UINT last_id_ = 0, last_refresh_ = 0;
  uint64_t held_[5] = {};  // frames held under one, 1, 2, 3, 4+ refreshes
  uint64_t dropped_ = 0, unresolved_ = 0, disjoint_ = 0, unavailable_polls_ = 0, empty_polls_ = 0;
  uint32_t queue_max_ = 0;
  double held_ms_min_ = 1e9, held_ms_max_ = 0.0, held_ms_sum_ = 0.0;
  double latency_min_ = 1e9, latency_max_ = 0.0, latency_sum_ = 0.0;
  uint64_t latency_n_ = 0;
  struct ReadyStat {
    uint64_t n = 0;
    double sum = 0.0, min = 1e9, max = -1e9;
  };
  ReadyStat ready_normal_, ready_slipped_;
  uint64_t flip_after_[3] = {};
  // Each present's call time by its number (GetLastPresentCount), for the call-to-flip latency, and
  // its frame's GPU fence value.
  std::atomic<UINT> call_id_[kCalls] = {};
  std::atomic<int64_t> call_qpc_[kCalls] = {};
  std::atomic<uint64_t> ready_value_[kCalls] = {};
  // The GPU fence after each present's paint (mutex_), and when the poll saw each value done.
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  ID3D12CommandQueue* fence_queue_ = nullptr;
  uint64_t fence_value_ = 0, fence_seen_ = 0;
  uint64_t ready_tag_[kCalls] = {};
  int64_t ready_qpc_[kCalls] = {};
  // The phase lock's counters (the present path).
  std::atomic<uint64_t> locked_{0}, late_{0}, early_{0};
  std::atomic<int64_t> wait_sum_{0}, wait_max_{0};
  std::jthread thread_;  // last: joined first
};

FlipWatch g_flips;
#endif

uint32_t Multiplier() {
#if FM4EVER_DEV_TOOLS
  return uint32_t(std::clamp(REXCVAR_GET(fm4_framegen_multiplier), 2, 6));
#else
  return 2;
#endif
}

class Hook final : public rex::ui::d3d12::D3D12PresentHook {
 public:
  HRESULT CreateSwapChainForHwnd(IDXGIFactory2* factory, ID3D12CommandQueue* queue, HWND hwnd,
                                 const DXGI_SWAP_CHAIN_DESC1& desc, IDXGISwapChain1** out) override {
    if (!factory || !queue) return S_FALSE;
    swap_chain_made_ = true;
    // (Any swap chain made here, FM4ever's or the presenter's own from the same description.)
    allows_tearing_ = (desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return S_FALSE;
    // Streamline (an NVIDIA GPU): Reflex and the latency markers, with or without frame generation.
    bool streamline = streamline::Loaded() && streamline::SetDevice(device.Get());
    // Frame generation goes with the swap chain made now (NVIDIA and AMD: a new swap chain when it
    // is turned on or off, so that off costs nothing). Without it the swap chain is the presenter's
    // own, as before: Reflex and the latency markers need no proxy.
    Backend wanted = WantedBackend();
    // NVIDIA's wanted and Streamline started without its plugin (FRAME GENERATION was off at
    // start): Streamline restarted with it, here, before the swap chain.
    if (wanted == Backend::kDlss && streamline && !streamline::FrameGen().tried) {
      streamline::LoadFrameGeneration(device.Get());
      streamline = streamline::DeviceSet();
      wanted = WantedBackend();
    }
    const streamline::Api& api = streamline::api();
    const streamline::FrameGenSupport support = streamline::FrameGen();
    g_recreation_requested.store(false);
    options_applied_ = false;
    tags_set_ = false;
    active_ = false;
    if (wanted != Backend::kDlss && streamline && support.supported && api.set_feature_loaded) {
      api.set_feature_loaded(sl::kFeatureDLSS_G, false);
    }
    if (wanted == Backend::kFsr) {
      const HRESULT hr = fsr_.CreateSwapChain(factory, queue, hwnd, desc, out);
      if (hr == S_OK) {
        g_backend.store(Backend::kFsr);
        g_loaded.store(true);
        REXLOG_INFO("[framegen] swap chain {}x{} through AMD's FidelityFX SDK, with FSR frame generation",
                    desc.Width, desc.Height);
        return S_OK;
      }
      REXLOG_WARN("[framegen] FSR frame generation's swap chain could not be made: a plain swap chain");
      failed_backend_ = Backend::kFsr;
      g_start_failed.store(true);
    }
    if (wanted != Backend::kDlss || !streamline) {
      if (wanted == Backend::kDlss) {
        failed_backend_ = Backend::kDlss;
        g_start_failed.store(true);
      }
      g_backend.store(Backend::kNone);
      g_loaded.store(false);
      return S_FALSE;
    }
    bool load = true;
    if (support.supported && api.set_feature_loaded) {
      const sl::Result r = api.set_feature_loaded(sl::kFeatureDLSS_G, load);
      if (r != sl::Result::eOk && load) {
        REXLOG_WARN("[framegen] DLSS frame generation could not be loaded ({})", int(r));
        load = false;
      }
    } else {
      load = false;
    }
    // Frame generation that cannot start here is not asked for again at every present (each ask
    // re-made the swap chain and dropped a frame): the presenter's plain swap chain, until the
    // setting or the upscaler changes.
    auto plain = [&](const char* why) {
      if (load && support.supported && api.set_feature_loaded) api.set_feature_loaded(sl::kFeatureDLSS_G, false);
      REXLOG_WARN("[framegen] {}; a plain swap chain", why);
      failed_backend_ = Backend::kDlss;
      g_start_failed.store(true);
      g_backend.store(Backend::kNone);
      g_loaded.store(false);
      return S_FALSE;
    };
    if (!load) {
      failed_backend_ = Backend::kDlss;  // (Streamline's swap chain, for Reflex, without it)
      g_start_failed.store(true);
    }
    IDXGIFactory2* proxy = factory;
    proxy->AddRef();
    if (!api.upgrade_interface ||
        api.upgrade_interface(reinterpret_cast<void**>(&proxy)) != sl::Result::eOk) {
      proxy->Release();
      return plain("Streamline's proxy factory unavailable");
    }
    const HRESULT hr = proxy->CreateSwapChainForHwnd(queue, hwnd, &desc, nullptr, nullptr, out);
    proxy->Release();
    if (FAILED(hr)) {
      REXLOG_WARN("[framegen] the swap chain through Streamline failed ({:08X})", uint32_t(hr));
      if (out) *out = nullptr;
      return plain("no swap chain through Streamline");
    }
    g_loaded.store(load);
    g_backend.store(load ? Backend::kDlss : Backend::kNone);
    REXLOG_INFO("[framegen] swap chain {}x{} through Streamline{}", desc.Width, desc.Height,
                load ? ", with DLSS frame generation" : "");
    return S_OK;
  }

  void BeforeSwapChainChange(bool released) override {
#if FM4EVER_DEV_TOOLS
    g_flips.Detach();  // attached again after the change
#endif
    if (g_backend.load() == Backend::kFsr) {
      // AMD: generation's context goes before the buffers change; the swap chain's context before
      // the proxy is let go.
      fsr_.BeforeSwapChainChange(released);
      active_ = false;
      if (released) {
        g_backend.store(Backend::kNone);
        g_loaded.store(false);
      }
      return;
    }
    // Off before the buffers change (NVIDIA: frame generation off before a resize or a mode change).
    if (g_loaded.load() && active_) {
      SetMode(false);
      active_ = false;
    }
    if (released) {
      ClearTags();
      g_loaded.store(false);
      g_backend.store(Backend::kNone);
    }
  }

  void AfterSwapChainChange(IDXGISwapChain3* swap_chain, uint32_t width, uint32_t height,
                            DXGI_FORMAT format, bool hdr10) override {
#if FM4EVER_DEV_TOOLS
    if (REXCVAR_GET(fm4_flips_report_seconds) > 0) g_flips.Attach(swap_chain);
#else
    (void)swap_chain;
#endif
    width_ = width;
    height_ = height;
    format_ = format;
    hdr10_ = hdr10;
    options_applied_ = false;
    refresh_hz_ = DisplayRefresh();
    refresh_read_ = Clock::now();
    fsr_.AfterSwapChainChange(width, height, format, hdr10);
  }

  bool WantsHudless() override { return g_loaded.load() && REXCVAR_GET(fm4_frame_generation); }

  void BeforePresent(Present& p) override {
    // The setting changed (on / off, the upscaler, DLSS found): a new swap chain with or without
    // frame generation (it is made at the next paint).
    const Backend wanted = WantedBackend();
    const Backend backend = g_backend.load();
    // A frame generation that failed to start is tried again only once the setting (or the upscaler)
    // has changed.
    if (wanted != failed_backend_) failed_backend_ = Backend::kNone;
    g_start_failed.store(failed_backend_ != Backend::kNone);
    if (swap_chain_made_ && wanted != backend && wanted != failed_backend_ &&
        !g_recreation_requested.exchange(true)) {
      REXLOG_INFO("[framegen] {} wanted instead of {}: the swap chain is made again",
                  BackendName(wanted), BackendName(backend));
      rex::ui::d3d12::RequestD3D12SwapChainRecreation();
    }
    const uint64_t frame = p.new_frame ? p.frame_id : 0;
    // Reflex: the setting; frame generation needs it on (NVIDIA requires Reflex with it).
    int reflex = LowLatencySetting();
    if (backend == Backend::kDlss && REXCVAR_GET(fm4_frame_generation)) reflex = std::max(reflex, 1);
    if (frame) streamline::Marker(sl::PCLMarker::eRenderSubmitEnd, frame);

    bool active = false;
    if (backend == Backend::kFsr) {
      // AMD's: the frame's inputs and its configuration at every present; the SDK's swap chain paces
      // the frames itself (with VSYNC ON the drawn frames at most half the refresh, every frame shown
      // on its own refresh; AMD's frame-interpolation-swap-chain.md).
      renderer::exec::FrameGenInputs inputs;
      bool have = false;
      {
        std::lock_guard lock(g_inputs_mutex);
        if (frame && g_inputs_frame == frame) {
          inputs = g_inputs;
          have = true;
        }
      }
      const bool wanted_here = have && REXCVAR_GET(fm4_frame_generation) && !p.ui_drawers;
      const Clock::time_point now = Clock::now();
      const double frame_ms =
          last_present_ == Clock::time_point{} ? 16.7
                                               : std::chrono::duration<double, std::milli>(now - last_present_).count();
      last_present_ = now;
      active = fsr_.BeforePresent(p, wanted_here ? &inputs : nullptr, std::min(frame_ms, 100.0));
      if (active != active_) {
        REXLOG_INFO("[framegen] FSR frame generation {}", active ? "on" : "off");
        active_ = active;
      }
    } else if (backend == Backend::kDlss) {
      // The proxy owns the presentation queue: no restart of queued presents.
      p.flags &= ~UINT(DXGI_PRESENT_RESTART);
      renderer::exec::FrameGenInputs inputs;
      bool have = false;
      uint64_t inputs_frame = 0;
      {
        std::lock_guard lock(g_inputs_mutex);
        inputs_frame = g_inputs_frame;
        if (frame && g_inputs_frame == frame) {
          inputs = g_inputs;
          have = true;
        }
      }
      // A frame it may run on (its inputs were made: races and replays), its first present, no UI drawn over it (an
      // achievement notification or an overlay: those paints come at the display's rate).
      active = have && REXCVAR_GET(fm4_frame_generation) && !p.ui_drawers;
      tag_failure_ = nullptr;
      if (active) active = Tag(inputs, p, frame);
#if FM4EVER_DEV_TOOLS
      if (REXCVAR_GET(fm4_debug_framegen_log) && active_ && !active && off_logs_ < 200) {
        ++off_logs_;
        REXLOG_INFO("[framegen] off at a present: frame {} (new {}, presenter's id {}), inputs for {}, "
                    "UI drawers {}, tagging {}",
                    frame, p.new_frame, p.frame_id, inputs_frame, p.ui_drawers,
                    tag_failure_ ? tag_failure_ : "not tried / ok");
      }
#endif
      if (!active && tags_set_) ClearTags();
      if (active != active_ || !options_applied_) {
        if (active && !active_) first_frame_ = true;  // no history at the switch
        SetMode(active);
        active_ = active;
      }
    }
    // G-SYNC with VSYNC ON while Reflex is on (LOW LATENCY, or DLSS frame generation, which needs
    // it): presented without waiting for the vblank (G-SYNC keeps the picture whole), Reflex's own
    // limit holding the frames shown under the refresh - NVIDIA's G-SYNC setup (VSync left to the
    // driver, Reflex's limit). With the game's own vblank wait and Reflex on, the driver held the
    // frames to 116 a second on the player's 240 Hz G-SYNC display - its limit for a 120 Hz refresh -
    // in menus and races, with or without frame generation (178-193 with LOW LATENCY OFF,
    // 116 with it ON); and DLSS's pacer then kept the frames shown to a whole fraction of the
    // refresh (116 drawn, 58 with frame generation).
    uint32_t limit_us = 0;
    // (Decided by the settings, not by each present: UI paints go out without the wait anyway, and the
    // limit stays put across them.)
    const bool reflex_on = reflex > 0 && streamline::LowLatencyAvailable();
    if (reflex_on) RefreshRateNowAndThen();
    if (reflex_on && REXCVAR_GET(d3d12_present_vsync) && GsyncPath()) {
      if (p.sync_interval == 1) {
        p.sync_interval = 0;
        if (allows_tearing_) p.flags |= DXGI_PRESENT_ALLOW_TEARING;
      }
      // NVIDIA's G-SYNC limit for a refresh rate (Reflex's own: 224 at 240 Hz, 116 at 120 Hz). With
      // frame generation the driver's limit counts every frame presented, the generated ones too
      // (the player's race, a limit of 112 a second gave 112 shown, 56 drawn), so it is
      // the shown frames' limit as it is: the drawn frames get it divided by the multiplier.
      const double shown = refresh_hz_ - refresh_hz_ * refresh_hz_ / 3600.0;
      limit_us = uint32_t(1e6 / shown + 0.5);
    }
    MatchInterval(p, backend);
    LockPhase(p);
    streamline::ApplyReflexMode(reflex, limit_us);
    if (frame) streamline::Marker(sl::PCLMarker::ePresentStart, frame);
    present_frame_ = frame;
    presented_active_ = active;
#if FM4EVER_DEV_TOOLS
    present_ready_ = 0;
    if (REXCVAR_GET(fm4_flips_report_seconds) > 0 && g_flips.Attached()) present_ready_ = g_flips.SignalReady(p.queue);
    present_call_ = REXCVAR_GET(fm4_flips_report_seconds) > 0 ? QpcNow() : 0;
#endif
  }

  void AfterPresent(const Present& p, HRESULT result) override {
#if FM4EVER_DEV_TOOLS
    if (present_call_) {
      UINT id = 0;
      if (p.swap_chain && SUCCEEDED(result)) p.swap_chain->GetLastPresentCount(&id);
      g_flips.NotePresent(QpcNow() - present_call_, p.sync_interval, p.ui_drawers, id, present_call_,
                          present_ready_);
      if (!g_flips.Attached() && p.swap_chain) g_flips.Attach(p.swap_chain);
    }
    if (REXCVAR_GET(fm4_debug_window_topmost) && !topmost_set_) {
      // Asynchronous: never waits on the window's own thread.
      if (HWND window = static_cast<HWND>(fm4::settings::GameWindowHandle())) {
        topmost_set_ = SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS) != FALSE;
        REXLOG_INFO("[flips] test aid: the game's window kept above the others ({})", topmost_set_ ? "set" : "failed");
      }
    }
#else
    (void)p;
#endif
    if (present_frame_) streamline::Marker(sl::PCLMarker::ePresentEnd, present_frame_);
    const Clock::time_point now = Clock::now();
    uint32_t generated = 0;
    if (g_backend.load() == Backend::kFsr) {
      // The frames AMD's swap chain generated at this present (its dispatch counts them).
      generated = fsr_.TakeGenerated();
      if (present_frame_) {
        shown_ += 1 + generated;
        ++real_;
      }
    } else if (g_loaded.load() && present_frame_) {
      const streamline::Api& api = streamline::api();
      sl::DLSSGState state{};
      if (api.dlssg_get_state && api.dlssg_get_state(viewport_, state, nullptr) == sl::Result::eOk) {
        shown_ += presented_active_ ? std::max(1u, state.numFramesActuallyPresented) : 1;
        if (presented_active_ && state.numFramesActuallyPresented > 1) {
          generated = state.numFramesActuallyPresented - 1;
        }
        ++presented_raw_[std::min(state.numFramesActuallyPresented, 2u)];
        if (presented_active_ && state.status != sl::DLSSGStatus::eOk && !status_logged_) {
          status_logged_ = true;
          REXLOG_WARN("[framegen] DLSS frame generation reports status {:#x} (resolution too low 1, "
                      "Reflex missing 2, HDR format 4, constants 8, back buffer index 16)",
                      uint32_t(state.status));
        }
        max_generated_ = state.numFramesToGenerateMax;
      }
      ++real_;
    }
    g_images_total.fetch_add(1 + generated, std::memory_order_relaxed);
    g_generated_total.fetch_add(generated, std::memory_order_relaxed);
    if (FAILED(result) && !present_failure_logged_) {
      present_failure_logged_ = true;
      REXLOG_WARN("[framegen] a present through Streamline failed ({:08X})", uint32_t(result));
    }
    // The overlay's shown frame rate, every half second.
    if (window_start_ == Clock::time_point{}) window_start_ = now;
    const double seconds = std::chrono::duration<double>(now - window_start_).count();
    if (seconds >= 0.5) {
      const bool generating = active_ && shown_ > real_;
      g_shown_fps.store(generating ? double(shown_) / seconds : 0.0);
#if FM4EVER_DEV_TOOLS
      if (REXCVAR_GET(fm4_debug_framegen_log) && (log_count_++ % 2) == 0) {
        REXLOG_INFO("[framegen] {:.1f} real frames/s, {:.1f} shown; active {}, Reflex {}, up to {} "
                    "generated; frames presented per present 0/1/2+: {}/{}/{}; steps presented "
                    "again {}",
                    real_ / seconds, shown_ / seconds, active_, streamline::ReflexMode(),
                    max_generated_, presented_raw_[0], presented_raw_[1], presented_raw_[2],
                    repeated_steps_);
      }
#endif
      presented_raw_[0] = presented_raw_[1] = presented_raw_[2] = 0;
      shown_ = real_ = 0;
      window_start_ = now;
    }
  }

  void PresenterDestroyed() override {
#if FM4EVER_DEV_TOOLS
    g_flips.Stop();
#endif
    fsr_.Shutdown();
    g_backend.store(Backend::kNone);
    ClearTags();
    g_loaded.store(false);
    streamline::Shutdown();
  }

 private:
  // The frame's common constants and its tags (all valid until its present).
  bool Tag(const renderer::exec::FrameGenInputs& in, const Present& p, uint64_t frame) {
    const streamline::Api& api = streamline::api();
    sl::FrameToken* token = streamline::Token(frame);
    if (!token || !api.set_constants || !api.set_tag_for_frame || !in.depth || !in.motion) {
      tag_failure_ = "no token or inputs";
      return false;
    }
    sl::Constants c{};
    auto matrix = [](const float m[16], sl::float4x4& out) {
      for (uint32_t r = 0; r < 4; ++r) out.setRow(r, sl::float4(m[r * 4], m[r * 4 + 1], m[r * 4 + 2], m[r * 4 + 3]));
    };
    matrix(in.view_to_clip, c.cameraViewToClip);
    matrix(in.clip_to_view, c.clipToCameraView);
    matrix(in.clip_to_prev_clip, c.clipToPrevClip);
    matrix(in.prev_clip_to_clip, c.prevClipToClip);
    for (uint32_t r = 0; r < 4; ++r) {
      c.clipToLensClip.setRow(r, sl::float4(r == 0, r == 1, r == 2, r == 3));
    }
    c.jitterOffset = sl::float2(in.jitter[0], in.jitter[1]);
    c.mvecScale = sl::float2(1.0f / float(in.width), 1.0f / float(in.height));
    c.cameraPinholeOffset = sl::float2(0.0f, 0.0f);
    c.cameraPos = sl::float3(in.position[0], in.position[1], in.position[2]);
    c.cameraUp = sl::float3(in.up[0], in.up[1], in.up[2]);
    c.cameraRight = sl::float3(in.right[0], in.right[1], in.right[2]);
    c.cameraFwd = sl::float3(in.forward[0], in.forward[1], in.forward[2]);
    c.cameraNear = in.near_z;
    c.cameraFar = in.far_z;
    c.cameraFOV = in.fov_y;
    c.cameraAspectRatio = in.aspect;
    c.depthInverted = sl::Boolean::eFalse;  // NDC z, near 0
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = (in.reset || first_frame_) ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    first_frame_ = false;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;
    // A game step drawn twice (the GPU thread now and then executes a frame of the step it drew
    // last): its constants stay the first drawing's - Streamline takes one set per frame.
    if (frame != constants_frame_) {
      if (api.set_constants(c, *token, viewport_) != sl::Result::eOk) {
        tag_failure_ = "constants refused";
        return false;
      }
      constants_frame_ = frame;
    } else {
      ++repeated_steps_;
    }
    sl::Resource depth(sl::ResourceType::eTex2d, in.depth,
                       uint32_t(renderer::exec::FrameGenInputs::kState));
    sl::Resource motion(sl::ResourceType::eTex2d, in.motion,
                        uint32_t(renderer::exec::FrameGenInputs::kState));
    sl::Resource hudless(sl::ResourceType::eTex2d, p.hudless, uint32_t(kHudlessState));
    const sl::Extent render = {0, 0, in.width, in.height};
    // The picture's place in the back buffer: the guest output's rectangle (bars beside a 16:9
    // picture on a wider window are copied as they are). The depth and the motion vectors cover
    // it; the HUD-less copy is the back buffer's size, so it takes the same rectangle.
    sl::Extent picture = {0, 0, p.width, p.height};
    if (p.output_rect[2] > 0 && p.output_rect[3] > 0 && p.output_rect[0] >= 0 && p.output_rect[1] >= 0 &&
        uint32_t(p.output_rect[0] + p.output_rect[2]) <= p.width &&
        uint32_t(p.output_rect[1] + p.output_rect[3]) <= p.height) {
      picture = {uint32_t(p.output_rect[1]), uint32_t(p.output_rect[0]), uint32_t(p.output_rect[2]),
                 uint32_t(p.output_rect[3])};
    }
    sl::ResourceTag tags[4] = {
        sl::ResourceTag(&depth, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &render),
        sl::ResourceTag(&motion, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &render),
        sl::ResourceTag(p.hudless ? &hudless : nullptr, sl::kBufferTypeHUDLessColor,
                        sl::ResourceLifecycle::eValidUntilPresent, &picture),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle{}, &picture)};
    if (api.set_tag_for_frame(*token, viewport_, tags, 4, nullptr) != sl::Result::eOk) {
      tag_failure_ = "tags refused";
      return false;
    }
    tags_set_ = true;
#if FM4EVER_DEV_TOOLS
    if (REXCVAR_GET(fm4_debug_framegen_dump) > 0 && ++tagged_ % uint32_t(REXCVAR_GET(fm4_debug_framegen_dump)) == 0 &&
        tagged_ / uint32_t(REXCVAR_GET(fm4_debug_framegen_dump)) <= 8) {
      Dump(in, p, frame, c);
    }
#endif
    return true;
  }

#if FM4EVER_DEV_TOOLS
  // fm4_debug_framegen_dump: the frame's tagged inputs into the logs folder, for
  // a development check (the motion vectors against the camera's reprojection of the
  // depth, the depth against the picture).
  void Dump(const renderer::exec::FrameGenInputs& in, const Present& p, uint64_t frame, const sl::Constants& c) {
    const std::filesystem::path folder = fm4::install_paths::LogsDir(REXCVAR_GET(log_file));
    struct Item {
      const char* name;
      ID3D12Resource* resource;
      D3D12_RESOURCE_STATES state;
    } items[] = {{"depth", in.depth, D3D12_RESOURCE_STATES(renderer::exec::FrameGenInputs::kState)},
                 {"motion", in.motion, D3D12_RESOURCE_STATES(renderer::exec::FrameGenInputs::kState)},
                 {"hudless", p.hudless, D3D12_RESOURCE_STATES(kHudlessState)}};
    std::string text = fmt::format("frame {}\n", frame);
    for (const Item& item : items) {
      std::vector<uint8_t> bytes;
      uint32_t row_bytes = 0, rows = 0;
      if (!item.resource || !ReadTexture(p.queue, item.resource, item.state, &bytes, &row_bytes, &rows)) {
        text += fmt::format("{} unread\n", item.name);
        continue;
      }
      const D3D12_RESOURCE_DESC desc = item.resource->GetDesc();
      if (FILE* f = _wfopen((folder / fmt::format("framegen{}-{}.bin", tagged_, item.name)).c_str(), L"wb")) {
        std::fwrite(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
      }
      text += fmt::format("{} {} {} format {} row_bytes {}\n", item.name, desc.Width, rows,
                          uint32_t(desc.Format), row_bytes);
    }
    auto matrix = [&](const char* name, const sl::float4x4& m) {
      text += name;
      for (uint32_t r = 0; r < 4; ++r) {
        text += fmt::format(" {} {} {} {}", m[r].x, m[r].y, m[r].z, m[r].w);
      }
      text += "\n";
    };
    matrix("view_to_clip", c.cameraViewToClip);
    matrix("clip_to_view", c.clipToCameraView);
    matrix("clip_to_prev_clip", c.clipToPrevClip);
    matrix("prev_clip_to_clip", c.prevClipToClip);
    text += fmt::format("render {} {}\njitter {} {}\nmvec_scale {} {}\n", in.width, in.height,
                        c.jitterOffset.x, c.jitterOffset.y, c.mvecScale.x, c.mvecScale.y);
    text += fmt::format("camera pos {} {} {} up {} {} {} right {} {} {} fwd {} {} {}\n", c.cameraPos.x,
                        c.cameraPos.y, c.cameraPos.z, c.cameraUp.x, c.cameraUp.y, c.cameraUp.z,
                        c.cameraRight.x, c.cameraRight.y, c.cameraRight.z, c.cameraFwd.x, c.cameraFwd.y,
                        c.cameraFwd.z);
    text += fmt::format("near {} far {} fov {} aspect {} reset {}\n", c.cameraNear, c.cameraFar,
                        c.cameraFOV, c.cameraAspectRatio, int(c.reset));
    text += fmt::format("output {} {} format {} hdr10 {}\noutput_rect {} {} {} {}\n", p.width, p.height,
                        uint32_t(p.format), p.hdr10, p.output_rect[0], p.output_rect[1], p.output_rect[2],
                        p.output_rect[3]);
    if (FILE* f = _wfopen((folder / fmt::format("framegen{}.txt", tagged_)).c_str(), L"wb")) {
      std::fwrite(text.data(), 1, text.size(), f);
      std::fclose(f);
    }
    REXLOG_INFO("[framegen] frame {}'s inputs written to {}", frame, fm4::PathText(folder / fmt::format("framegen{}.txt", tagged_)));
  }
  uint32_t tagged_ = 0;
#endif

  // A display refreshing with G-SYNC now (VRR on), its refresh known, and the test aid keeping the
  // game's own vblank wait off. VRR only possible (windowed, an overlay over the game: the driver
  // refreshes at the fixed rate) keeps the vblank wait, so VSYNC ON never tears.
  bool GsyncPath() const {
#if FM4EVER_DEV_TOOLS
    if (REXCVAR_GET(fm4_debug_framegen_app_vsync)) return false;
#endif
    return refresh_hz_ > 30.0 && fm4::gpu::CurrentVrrState() == fm4::gpu::VrrState::kOn;
  }

  // A frame rate a whole fraction of the refresh (60 on 120 Hz) presented with sync
  // interval 1 is shown for 1 refresh and the next for 3 whenever its present lands near a
  // vblank (the CPU pacer and the GPU's finish jitter by a fraction of a millisecond, the
  // game's 60 and the display's clock drift apart): the picture shakes on a pan (GitHub
  // issue 33). Sync interval N = refresh / frame rate holds each frame for N refreshes from
  // the last flip, as the driver's 1/2 Refresh Rate V-Sync does. Only the number given to
  // Present changes: the frames, the pacer and the game's timing stay as they are. Not for
  // VSYNC OFF and the G-SYNC path above (interval 0), UI paints (interval 0, the UI
  // thread), frame generation (its own swap chain and pacer) or FRAME RATE UNLIMITED.
  void MatchInterval(Present& p, Backend backend) {
    if (p.sync_interval != 1 || p.ui_drawers) return;
    uint32_t n = 1;
    double refresh = 0.0, frame_hz = 0.0;
    if (REXCVAR_GET(fm4_present_interval_match) && backend == Backend::kNone &&
        REXCVAR_GET(fm4_frame_rate) >= 0) {
      const double period_ms = fm4::game::GameLoopFramePeriodMs();
      frame_hz = period_ms > 0.0 ? 1000.0 / period_ms : 0.0;
      refresh = ExactRefresh();
      n = MatchedInterval(refresh, frame_hz);
    }
    if (n != matched_interval_) {
      matched_interval_ = n;
      if (n > 1) {
        REXLOG_INFO("[present] sync interval {}: each frame held for {} refreshes (the display {:.3f} Hz, "
                    "the game's frame rate {:.2f})",
                    n, n, refresh, frame_hz);
      } else {
        REXLOG_INFO("[present] sync interval 1 (the display {:.3f} Hz, the game's frame rate {:.2f}{})",
                    refresh, frame_hz, REXCVAR_GET(fm4_present_interval_match) ? "" : ", fm4_present_interval_match off");
      }
    }
    p.sync_interval = n;
  }

  // The sync interval alone does not hold the frames for N refreshes: the player's [flips] log
  // (windowed and borderless, 120.000 Hz, interval 2) showed bursts of frames held 1 and 3
  // refreshes in equal numbers (up to 187 / 227 / 186 in 10 s) beating with clean stretches (0 / 600 /
  // 0) over a minute or two - each present takes the vblank after it, the presents keep the guest's
  // 60.000 Hz host clock, and as that drifts against the display's clock their phase passes a vblank,
  // where a fraction of a millisecond decides between two refreshes. So each present of a new frame
  // waits for the middle of a refresh on the display's vblank grid
  // (VblankClock), every frame N refreshes after the last. The game's frames and their timing are
  // untouched; only the present is held, at most about a refresh and a half.
  // Measured (the player's PC, 120.000 Hz, [flips] with the window kept on top):
  // borderless (the frames flipped on their own, flip 4.1 ms after the call): held 2 refreshes
  // except where the game's own frame came late (a 3, no 1 after it); without the lock, 1 / 3
  // bursts. In a window the desktop composes (flip 12.5 ms after the call, interval 2 counted from
  // the call) bursts of a refresh-late flip stayed with or without the lock and at any phase tried
  // (0.1, 0.5 of a refresh): the compositor's, not the present's timing.
  // Re-anchoring: a frame arriving later than a quarter refresh past its point goes one refresh later
  // (the frame before stays a refresh longer); frames so early that they would wait more than a
  // refresh (twice in a row) go one refresh earlier (the frame before stays a refresh less).
  // Between the two there is a refresh and a quarter of drift: at 120.000 Hz against the guest's
  // 60.000 Hz that is minutes; at 119.88 Hz (59.94 frames' worth a second against 60) a re-anchor
  // about every 8-10 s, one frame held 1 refresh - instead of seconds-long bursts of 1s and 3s.
  void LockPhase(Present& p) {
    bool want = p.sync_interval >= 2 && matched_interval_ >= 2 && !p.ui_drawers && p.new_frame &&
                REXCVAR_GET(fm4_present_phase_lock);
    // VRR refreshing (G-SYNC): the display follows the flips, there is no fixed grid to lock to.
    if (want && fm4::gpu::CurrentVrrState() == fm4::gpu::VrrState::kOn) {
      want = false;
      if (lock_state_ != 3) {
        lock_state_ = 3;
        REXLOG_INFO("[present] phase lock off while the display refreshes with VRR");
      }
    }
    if (!want) {
      if (!p.ui_drawers) lock_anchored_ = false;
      return;
    }
    const VblankClock::Grid grid = DisplayGrid();
    const int64_t now = QpcNow();
    if (grid.period <= 0.0 || now - grid.newest > int64_t(QpcPerMs() * 100.0)) {
      // No grid yet (the clock starts at the first ask) or the display stopped answering.
      if (lock_state_ != 1) {
        lock_state_ = 1;
        REXLOG_INFO("[present] phase lock waiting for the display's vblanks; presents as drawn until then");
      }
      lock_anchored_ = false;
      return;
    }
    if (lock_state_ != 2) {
      lock_state_ = 2;
      REXLOG_INFO("[present] phase lock on: each frame presented at the middle of a refresh, every {} "
                  "refreshes (the display's vblanks every {:.4f} ms)",
                  p.sync_interval, grid.period / QpcPerMs());
    }
    const double period = grid.period;
    const uint32_t n = p.sync_interval;
    double phase = 0.5;
#if FM4EVER_DEV_TOOLS
    phase = std::clamp(REXCVAR_GET(fm4_debug_present_phase), 0.05, 0.95);
#endif
    auto point = [&](int64_t j) { return grid.origin + (double(j) + phase) * period; };
    int64_t j;
    int late = 0, early = 0;
    if (!lock_anchored_ || n != lock_n_ ||
        double(now - lock_last_call_) > double(n) * period * 4.0) {
      // A fresh start: the next middle of a refresh.
      j = int64_t(std::ceil((double(now) - grid.origin) / period - 0.5));
    } else {
      j = lock_j_ + int64_t(n);
      double wait = point(j) - double(now);
      while (wait < -0.25 * period) {
        ++j;
        ++late;
        wait += period;
      }
      // Earlier once frames keep coming early (two in a row: a loading screen's uneven frames
      // otherwise swing it back and forth). The present waits at most about a refresh: longer
      // holds of the GPU thread, which the game's render thread waits on, delayed the next frames
      // and cost the 1 % low (36 against 54 fps).
      early_run_ = !late && wait > 1.0 * period ? early_run_ + 1 : 0;
      if (early_run_ >= 2) {
        --j;
        ++early;
        early_run_ = 0;
      }
    }
#if FM4EVER_DEV_TOOLS
    // Test aid: the frame's GPU work waited for before the call
    // too (no fewer late flips, and the GPU thread held longer).
    if (REXCVAR_GET(fm4_debug_present_wait_gpu)) {
      const double ready_margin = QpcPerMs() * 0.5;
      if (WaitGpu(p.queue, int64_t(point(j) - ready_margin)) == GpuWait::kLate) {
        ++j;
        ++late;
      }
    }
#endif
    const int64_t call = int64_t(point(j));
    if (call > QpcNow()) WaitUntilQpc(call);
#if FM4EVER_DEV_TOOLS
    const int64_t waited = std::max<int64_t>(0, call - now);
#endif
    lock_j_ = j;
    lock_n_ = n;
    lock_last_call_ = std::max(call, now);
    lock_anchored_ = true;
#if FM4EVER_DEV_TOOLS
    if (REXCVAR_GET(fm4_flips_report_seconds) > 0) g_flips.NoteLock(waited, late, early);
#else
    (void)late, (void)early;
#endif
  }

  // LockPhase's wait for the frame's GPU work: `queue` set, a new fence value is signaled on it
  // first (after the paint); null, the last value is waited for again. Until QPC `until`.
  enum class GpuWait { kDone, kLate, kNone };
  GpuWait WaitGpu(ID3D12CommandQueue* queue, int64_t until) {
    if (queue) {
      if (queue != gpu_queue_) {
        gpu_fence_.Reset();
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gpu_fence_)))) {
          gpu_fence_.Reset();
        }
        gpu_queue_ = queue;
        gpu_value_ = 0;
      }
      if (!gpu_fence_ || FAILED(queue->Signal(gpu_fence_.Get(), gpu_value_ + 1))) return GpuWait::kNone;
      ++gpu_value_;
    }
    if (!gpu_fence_) return GpuWait::kNone;
    if (gpu_fence_->GetCompletedValue() >= gpu_value_) return GpuWait::kDone;
    if (!gpu_event_) gpu_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!gpu_event_) return GpuWait::kNone;
    ResetEvent(gpu_event_);
    if (FAILED(gpu_fence_->SetEventOnCompletion(gpu_value_, gpu_event_))) return GpuWait::kNone;
    const int64_t now = QpcNow();
    if (until > now) WaitForSingleObject(gpu_event_, DWORD(std::ceil(double(until - now) / QpcPerMs())));
    return gpu_fence_->GetCompletedValue() >= gpu_value_ ? GpuWait::kDone : GpuWait::kLate;
  }

  // The refresh rate again every few seconds (a display's mode can change without a new swap chain).
  void RefreshRateNowAndThen() {
    const Clock::time_point now = Clock::now();
    if (now - refresh_read_ < std::chrono::seconds(3)) return;
    refresh_read_ = now;
    if (const double hz = DisplayRefresh(); hz > 0.0) refresh_hz_ = hz;
  }

  // NVIDIA: tags set to null when they cannot be kept valid (out of races, a menu).
  void ClearTags() {
    const streamline::Api& api = streamline::api();
    if (!tags_set_ || !api.set_tag_for_frame) return;
    tags_set_ = false;
    sl::FrameToken* token = streamline::Token(present_frame_ ? present_frame_ : 1);
    if (!token) return;
    // (The back buffer keeps an extent, the whole: Streamline warns about one without.)
    const sl::Extent whole = {0, 0, width_, height_};
    sl::ResourceTag tags[4] = {
        sl::ResourceTag(nullptr, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent),
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle{},
                        width_ && height_ ? &whole : nullptr)};
    api.set_tag_for_frame(*token, viewport_, tags, 4, nullptr);
  }

  // Generation on (in a race) or off, keeping its memory (no stutter when it comes back).
  void SetMode(bool on) {
    const streamline::Api& api = streamline::api();
    if (!api.dlssg_set_options) return;
    sl::DLSSGOptions options{};
    options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    options.mode = on ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
#if FM4EVER_DEV_TOOLS
    if (on && REXCVAR_GET(fm4_framegen_dynamic)) options.mode = sl::DLSSGMode::eDynamic;
#endif
    const uint32_t most = std::max(1u, max_generated_);
    options.numFramesToGenerate = std::clamp(Multiplier() - 1, 1u, most);
    options.numBackBuffers = 3;
    options.colorWidth = width_;
    options.colorHeight = height_;
    options.colorBufferFormat = uint32_t(format_);
    options.hudLessBufferFormat = uint32_t(format_);
    options.mvecBufferFormat = DXGI_FORMAT_R16G16_FLOAT;
    options.depthBufferFormat = DXGI_FORMAT_R32_FLOAT;
    const sl::Result r = api.dlssg_set_options(viewport_, options);
    options_applied_ = true;
    REXLOG_INFO("[framegen] DLSS frame generation {}{}", on ? "on" : "off (kept ready)",
                r == sl::Result::eOk ? "" : fmt::format(" - options refused ({})", int(r)));
  }

  FsrFrameGen fsr_;                   // AMD's frame generation (its swap chain while UPSCALING is FSR)
  bool swap_chain_made_ = false;      // the presenter made a swap chain through this hook
  Clock::time_point last_present_;    // FSR: the frame time between presents
  sl::ViewportHandle viewport_{0u};
  uint32_t width_ = 0, height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  bool hdr10_ = false;
  bool options_applied_ = false, tags_set_ = false, active_ = false, first_frame_ = true;
  bool status_logged_ = false, present_failure_logged_ = false;
  bool allows_tearing_ = false;  // the swap chain was made with DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
  double refresh_hz_ = 0;        // the game's display's refresh rate (at the swap chain's change)
  Clock::time_point refresh_read_;  // when refresh_hz_ was last read (RefreshRateNowAndThen)
  Backend failed_backend_ = Backend::kNone;  // frame generation that could not start (not asked again)
  const char* tag_failure_ = nullptr;  // why the last Tag failed (the dev log)
  uint64_t constants_frame_ = 0;       // the frame the last constants were set for
  uint32_t repeated_steps_ = 0;        // presents of a step already presented (the dev log)
  int off_logs_ = 0;
  uint32_t presented_raw_[3] = {};  // numFramesActuallyPresented: 0, 1, more (the dev log)
  uint64_t present_frame_ = 0;
  bool presented_active_ = false;
  uint32_t max_generated_ = 1;
  uint64_t shown_ = 0, real_ = 0;
  Clock::time_point window_start_;
  uint32_t matched_interval_ = 1;  // MatchInterval's last (logged when it changes)
  // LockPhase: the grid point of the last locked present, its interval and time; the logged state
  // (0 none, 1 waiting for vblanks, 2 locked).
  int64_t lock_j_ = 0, lock_last_call_ = 0;
  uint32_t lock_n_ = 0;
  bool lock_anchored_ = false;
  int lock_state_ = 0;
  int early_run_ = 0;  // frames in a row that came early enough for an earlier anchor
  // WaitGpu's fence on the presenter's queue, its last value and event.
  Microsoft::WRL::ComPtr<ID3D12Fence> gpu_fence_;
  ID3D12CommandQueue* gpu_queue_ = nullptr;
  uint64_t gpu_value_ = 0;
  HANDLE gpu_event_ = nullptr;
#if FM4EVER_DEV_TOOLS
  uint64_t log_count_ = 0;
  int64_t present_call_ = 0;  // QPC before Present ([flips] on), else 0
  bool topmost_set_ = false;  // fm4_debug_window_topmost applied
  uint64_t present_ready_ = 0;  // [flips]: the GPU fence value signaled before this present
#endif
};

Hook g_hook;

// The render-submit start marker: the GPU thread's first draw of a frame.
class Markers final : public rex::system::IGpuObserver {
 public:
  void OnDraw(const rex::system::GpuDrawInfo&) override {
    if (started_) return;
    started_ = true;
    if (const uint32_t step = fm4::gpu::GameStepOfGpuFrame()) {
      streamline::Marker(sl::PCLMarker::eRenderSubmitStart, step);
    }
  }
  void OnSwap(const rex::system::GpuSwapInfo&) override { started_ = false; }

 private:
  bool started_ = false;
};

Markers g_markers;

}  // namespace

void Install() {
  // NVIDIA's frame-generation plugin at start only when it runs from the start (about 4 s of the
  // start); else loaded when FRAME GENERATION is turned on with DLSS upscaling.
  streamline::Initialize(REXCVAR_GET(fm4_frame_generation) && REXCVAR_GET(fm4_renderer_upscaler) == 2);
  // On every GPU: FSR frame generation needs the hook too (NVIDIA's only on a GeForce).
  g_fsr_available = FsrFrameGen::Available(nullptr);
  rex::ui::d3d12::SetD3D12PresentHook(&g_hook);
}

void InstallMarkers(rex::system::IGraphicsSystem* graphics) {
  if (graphics && streamline::Loaded()) graphics->AddObserver(&g_markers);
}

void SetDlssAvailable(bool available) { g_dlss_available.store(available); }

bool InputsWanted() { return g_loaded.load() && REXCVAR_GET(fm4_frame_generation); }

void SetInputs(const renderer::exec::FrameGenInputs& inputs, uint64_t frame_id) {
  std::lock_guard lock(g_inputs_mutex);
  g_inputs = inputs;
  g_inputs_frame = frame_id;
}

bool FrameGenerationOffered(Upscaler upscaler, std::string* why) {
  if (upscaler == Upscaler::kFsr) return FsrFrameGen::Available(why);
  const streamline::FrameGenSupport support = streamline::FrameGen();
  if (!streamline::Loaded()) {
    *why = "Frame generation needs a GeForce RTX 40 or 50 series card.";
    return false;
  }
  if (!support.plugin) {
    *why = "Frame generation needs NVIDIA's frame generation files: add them in FM4ever Setup, "
           "NVIDIA DLSS.";
    return false;
  }
  // Not tried yet (the plugin loads when it is turned on): offered; once tried, Streamline's answer.
  if (support.tried && !support.supported) {
    *why = "Frame generation needs a GeForce RTX 40 or 50 series card, a recent NVIDIA driver and "
           "hardware-accelerated GPU scheduling on in Windows' graphics settings.";
    return false;
  }
  if (!g_dlss_available.load()) {
    *why = "Frame generation runs with NVIDIA DLSS upscaling, which needs NVIDIA's DLSS file: add "
           "it in FM4ever Setup, NVIDIA DLSS.";
    return false;
  }
  return true;
}

bool LowLatencyOffered() { return streamline::LowLatencyAvailable(); }

double ShownFrameRate() { return g_shown_fps.load(); }

bool StartFailed() { return g_start_failed.load(); }

void ImageCounts(uint64_t* images, uint64_t* generated) {
  *images = g_images_total.load(std::memory_order_relaxed);
  *generated = g_generated_total.load(std::memory_order_relaxed);
}

}  // namespace fm4::framegen
