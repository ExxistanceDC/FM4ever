#include "app/file_query_debug.h"

#if FM4EVER_DEV_TOOLS

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>

#include <rex/cvar.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/system/thread_state.h>

REXCVAR_DEFINE_STRING(fm4_debug_file_query_cache, "on", "FM4",
                      "Development: the SDK's cache of file-attribute answers and its memory of "
                      "the names a folder does not hold (the disc, the update, marketplace "
                      "content): on, off, or verify (every query resolved and compared with the "
                      "kept answer; mismatches logged)");
REXCVAR_DEFINE_STRING(fm4_debug_file_query_log, "", "FM4",
                      "Development: a CSV of every file-attribute query (time, guest thread, path, "
                      "device, answer, from the cache, verified, microseconds); empty = none");

namespace fm4::file_query_debug {
namespace {

rex::filesystem::VirtualFileSystem* g_vfs = nullptr;
std::mutex g_mutex;  // g_log, g_last_flush, g_last_report
FILE* g_log = nullptr;
std::chrono::steady_clock::time_point g_last_flush, g_last_report;
std::atomic<uint32_t> g_mismatches_logged{0};

#if defined(_WIN32)
double QpcMs() {
  static const double ms_per_tick = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1000.0 / double(f.QuadPart);
  }();
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return double(v.QuadPart) * ms_per_tick;
}
#else
double QpcMs() {  // the Linux build: the monotonic clock
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif

uint32_t GuestThread() {
  auto* state = rex::runtime::ThreadState::Get();
  return state ? state->thread_id() : 0;
}

void Report() {
  const auto s = g_vfs->attribute_cache_stats();
  const auto m = rex::filesystem::HostPathDevice::missing_name_stats();
  REXLOG_INFO("[file-query] {} queries, {} answered from the cache, {} kept, {} verified, {} mismatches, "
              "{} flushes; missing names: {} kept, {} lookups answered, {} verified, {} mismatches",
              s.queries, s.hits, s.stores, s.verified, s.mismatches, s.flushes, m.kept, m.answered, m.verified,
              m.mismatches);
}

void Observe(const rex::filesystem::AttributeQueryEvent& e) {
  if (e.mismatch && g_mismatches_logged.fetch_add(1) < 20) {
    REXLOG_ERROR("[file-query] verify: the kept answer for '{}' differs from the resolved one (found {} size "
                 "{} attributes {:#x})",
                 e.path, e.answer.found, e.answer.size, e.answer.attributes);
  }
  std::lock_guard lock(g_mutex);
  if (g_log) {
    std::fprintf(g_log, "%.3f,%X,\"%.*s\",\"%.*s\",%d,%d,%llu,%X,%d,%d,%d,%.1f\n", QpcMs(), GuestThread(),
                 int(e.path.size()), e.path.data(), int(e.device.size()), e.device.data(), e.cacheable ? 1 : 0,
                 e.answer.found ? 1 : 0, static_cast<unsigned long long>(e.answer.size), e.answer.attributes,
                 e.from_cache ? 1 : 0, e.verified ? 1 : 0, e.mismatch ? 1 : 0, double(e.elapsed_ns) / 1000.0);
  }
  // Runs end by a kill: the file is flushed and the totals logged as it goes.
  const auto now = std::chrono::steady_clock::now();
  if (g_log && now - g_last_flush >= std::chrono::seconds(1)) {
    g_last_flush = now;
    std::fflush(g_log);
  }
  if (now - g_last_report >= std::chrono::seconds(5)) {
    g_last_report = now;
    Report();
  }
}

}  // namespace

void Install(rex::filesystem::VirtualFileSystem* vfs) {
  if (!vfs) return;
  using rex::filesystem::AttributeCacheMode;
  const std::string mode = REXCVAR_GET(fm4_debug_file_query_cache);
  const std::string log = REXCVAR_GET(fm4_debug_file_query_log);
  if (mode == "off") {
    vfs->set_attribute_cache_mode(AttributeCacheMode::kOff);
  } else if (mode == "verify") {
    vfs->set_attribute_cache_mode(AttributeCacheMode::kVerify);
  } else if (mode != "on") {
    REXLOG_WARN("[file-query] fm4_debug_file_query_cache = '{}' is not on / off / verify; left on", mode);
  }
  if (mode == "on" && log.empty()) return;
  g_vfs = vfs;
  if (!log.empty()) {
    g_log = std::fopen(log.c_str(), "w");
    if (g_log) {
      std::fprintf(g_log, "qpc_ms,guest_thread,path,device,cacheable,found,size,attributes,from_cache,verified,"
                          "mismatch,us\n");
    } else {
      REXLOG_ERROR("[file-query] cannot write {}", log);
    }
  }
  g_last_report = std::chrono::steady_clock::now();
  vfs->set_attribute_query_observer(Observe);
  REXLOG_INFO("[file-query] cache {}{}{}", mode, log.empty() ? "" : ", log ", log);
}

}  // namespace fm4::file_query_debug

#else

namespace fm4::file_query_debug {
void Install(rex::filesystem::VirtualFileSystem*) {}
}  // namespace fm4::file_query_debug

#endif
