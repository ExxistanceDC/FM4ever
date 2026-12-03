// One WAV sound at a time through SDL's audio: the Linux build's achievement sound (app/achievement_toast.cpp) and its
// PlaySoundW (app/win32_shim.h). Windows plays both through PlaySoundW itself.
//
// The SDK's audio driver restarts SDL's audio subsystem to recover a lost or stale endpoint (SDK patches 0141 and
// 0168). SDL frees every stream opened with SDL_OpenAudioDeviceStream when its
// audio subsystem quits, so a pointer kept to one would be stale after a restart. The stream here is made with
// SDL_PROP_AUDIOSTREAM_AUTO_CLEANUP_BOOLEAN false and bound to a logical device opened for it: a restart only unbinds
// it (the sound stops) and closes the device, and the stream stays ours until the next Play or Stop destroys it. A
// device id is never handed out twice, so closing one a restart already closed touches nothing else.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

struct SDL_AudioStream;
struct SDL_AudioSpec;

namespace fm4 {

class SdlSound {
 public:
  SdlSound() = default;
  SdlSound(const SdlSound&) = delete;
  SdlSound& operator=(const SdlSound&) = delete;
  // No Stop here: FM4ever's instances are static and SDL may be gone by then; the process exit takes the stream.
  ~SdlSound() = default;

  // Plays a WAV file in memory (`size` bytes) once, stopping the one playing first. The samples are copied: the
  // caller's memory is free on return. Starts SDL's audio subsystem when it is not running. False when nothing plays
  // (SDL_GetError says why).
  bool Play(const void* wav, size_t size);
  // Stops the sound playing, if any.
  void Stop();

  // The sound's stream, or null when none is held (for the unit test).
  SDL_AudioStream* stream() const;

  // A stream for `spec` that SDL leaves alone when its audio subsystem quits (only unbinds it); null on failure.
  static SDL_AudioStream* NewKeptStream(const SDL_AudioSpec& spec);

 private:
  void StopLocked();

  mutable std::mutex mutex_;
  SDL_AudioStream* stream_ = nullptr;  // under mutex_
  uint32_t device_ = 0;                // SDL_AudioDeviceID, under mutex_
};

}  // namespace fm4
