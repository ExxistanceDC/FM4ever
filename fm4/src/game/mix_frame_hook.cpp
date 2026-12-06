// The guest XAudio renderer's frame tap: 0x82C61008 runs once per mixed frame (r4 = the frame:
// 6144 bytes = 256 samples x 6 channels of big-endian float, FL FR C LFE SL SR, channel after
// channel), called by the render-driver callback 0x82C61250 just before it hands the same buffer
// to XAudioSubmitRenderDriverFrame. Audio thread only.
//
// - The mix-block de-click (game\mix_declick.h), always on: an original-game flaw. The
//   frame is changed in place before the original runs, so what is submitted (and what the tap's
//   own capture copy gets) is the de-clicked frame. Its history is dropped after a gap of more than
//   50 ms between frames (a pause, a load, the audio device going away), so a step is only ever
//   judged against the frame that really came before. fm4_mix_declick_cuts (on by
//   default) adds its cut rule: a sound stopped dead into silence, however quiet. Its state is
//   logged once, at the first frame.
// - Development builds: fm4_debug_audio_dump appends each frame as submitted (after the de-click),
//   fm4_debug_audio_dump_raw each frame as the game mixed it (before), to files for offline
//   analysis; fm4_debug_audio_peak logs the largest sample once a
//   second.
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"
#include "game/mix_declick.h"

REXCVAR_DEFINE_BOOL(fm4_mix_declick_cuts, true, "FM4",
                    "The mix-block de-click also smooths a sound stopped dead on a block edge into "
                    "silence, however quiet (the menu ticks' pops). On by default; false "
                    "gives the old sound, to compare");
FM4_DEV_CVAR_BOOL(fm4_debug_audio_peak, false, "FM4",
                  "Test runs: log the peak of the game's mixed audio output once a second");
FM4_DEV_CVAR_STRING(fm4_debug_audio_dump, "", "FM4",
                    "Test runs: append every mixed audio frame the game submits to this file, raw "
                    "(256 samples x 6 channels of big-endian float, channel after channel), after "
                    "the mix-block de-click; recorded before audio_mute, so a muted run records "
                    "too; empty = off");
FM4_DEV_CVAR_STRING(fm4_debug_audio_dump_raw, "", "FM4",
                    "Test runs: as fm4_debug_audio_dump, the frames as the game mixed them, "
                    "before the mix-block de-click; empty = off");

REX_EXTERN(__imp__sub_82C61008);

namespace {

constexpr uint32_t kFrameBytes = fm4::mix_declick::kChannels * fm4::mix_declick::kFrameSamples * 4;
constexpr auto kHistoryGap = std::chrono::milliseconds(50);  // ~9 frames: anything longer is a break

struct FrameDump {
  std::FILE* file = nullptr;
  bool failed = false;
  uint32_t frames = 0;
  void Write(const std::string& path, const uint8_t* frame) {
    if (!file && !failed) {
      file = std::fopen(path.c_str(), "wb");
      failed = file == nullptr;
      REXLOG_INFO("[fm4] audio dump {}: {}", file ? "recording to" : "cannot open", path);
    }
    if (file) {
      std::fwrite(frame, 1, kFrameBytes, file);
      if (++frames % 188 == 0) std::fflush(file);  // 188 frames = 1.003 s at 48 kHz
    }
  }
};

fm4::mix_declick::State g_declick;
std::chrono::steady_clock::time_point g_last_frame;

// The guest's big-endian frame <-> host floats.
void LoadFrame(const uint8_t* guest, float frame[][fm4::mix_declick::kFrameSamples]) {
  float* out = &frame[0][0];
  for (uint32_t i = 0; i < kFrameBytes / 4; ++i) {
    uint32_t word;
    std::memcpy(&word, guest + i * 4, 4);
    out[i] = std::bit_cast<float>(std::byteswap(word));
  }
}

void StoreFrame(const float frame[][fm4::mix_declick::kFrameSamples], uint8_t* guest) {
  const float* in = &frame[0][0];
  for (uint32_t i = 0; i < kFrameBytes / 4; ++i) {
    const uint32_t word = std::byteswap(std::bit_cast<uint32_t>(in[i]));
    std::memcpy(guest + i * 4, &word, 4);
  }
}

}  // namespace

REX_HOOK_RAW(sub_82C61008) {
  if (ctx.r4.u32) {
    uint8_t* guest = base + ctx.r4.u32;
    if (!REXCVAR_GET(fm4_debug_audio_dump_raw).empty()) {
      static FrameDump raw;
      raw.Write(REXCVAR_GET(fm4_debug_audio_dump_raw), guest);
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - g_last_frame > kHistoryGap) g_declick.Reset();
    g_last_frame = now;
    float frame[fm4::mix_declick::kChannels][fm4::mix_declick::kFrameSamples];
    LoadFrame(guest, frame);
    const bool cuts = REXCVAR_GET(fm4_mix_declick_cuts);
    static bool reported = false;
    if (!reported) {
      reported = true;
      REXLOG_INFO("[fm4] mix de-click: cut rule {} (fm4_mix_declick_cuts)", cuts ? "on" : "off");
    }
    if (fm4::mix_declick::Process(frame, g_declick, cuts) > 0) {
      StoreFrame(frame, guest);
    }

    if (!REXCVAR_GET(fm4_debug_audio_dump).empty()) {
      static FrameDump dump;
      dump.Write(REXCVAR_GET(fm4_debug_audio_dump), guest);
    }
    if (REXCVAR_GET(fm4_debug_audio_peak)) {
      static float peak = 0.0f;
      static auto since = std::chrono::steady_clock::now();
      for (uint32_t offset = 0; offset < kFrameBytes; offset += 4) {
        const float sample = std::bit_cast<float>(fm4::guest::Load32(base, ctx.r4.u32 + offset));
        if (std::fabs(sample) > peak) peak = std::fabs(sample);
      }
      if (now - since >= std::chrono::seconds(1)) {
        REXLOG_INFO("[fm4] audio peak {:.4f}", peak);
        peak = 0.0f;
        since = now;
      }
    }
  }
  __imp__sub_82C61008(ctx, base);
}
