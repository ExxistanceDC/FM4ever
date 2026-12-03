// Debug tint: see debug_tint.h. Built into the development build only (fm4\CMakeLists.txt).
#include "gpu/debug_tint.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "exec/hud.h"

REXCVAR_DEFINE_STRING(fm4_debug_tint_shaders, "", "FM4",
                      "Test aid: the native renderer draws every draw of these vertex or pixel "
                      "shaders (hex microcode hashes, as fpk draws prints them; up to 4, "
                      "comma-separated) tinted magenta - its colour with green taken out, opaque - "
                      "to find which draw made a pixel. Read twice a second. Empty = off");

namespace fm4::debug_tint {
namespace {

// The setting into the renderer's list; logs a change.
void Apply(const std::string& text) {
  static std::string last;
  if (text == last) return;
  last = text;
  uint64_t hashes[renderer::exec::kDebugTintShaders] = {};
  int n = 0;
  for (const char* s = text.c_str(); *s && n < renderer::exec::kDebugTintShaders;) {
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s, &end, 16);
    if (end == s) {
      ++s;  // a separator
      continue;
    }
    if (v) hashes[n++] = uint64_t(v);
    s = end;
  }
  for (int i = 0; i < renderer::exec::kDebugTintShaders; ++i) {
    renderer::exec::g_debug_tint_shaders[i].store(hashes[i], std::memory_order_relaxed);
  }
  if (n) {
    REXLOG_INFO("[debug tint] the draws of {} shader(s) tinted: '{}'", n, text);
  } else {
    REXLOG_INFO("[debug tint] off");
  }
}

}  // namespace

void Start() {
  static bool started = false;
  if (started) return;
  started = true;
  // A thread of its own, so the settings overlay can set it later (a cvar read twice a second).
  std::thread([] {
    for (;;) {
      Apply(REXCVAR_GET(fm4_debug_tint_shaders));
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  }).detach();
}

}  // namespace fm4::debug_tint
