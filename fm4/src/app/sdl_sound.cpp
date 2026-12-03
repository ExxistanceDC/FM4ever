// One WAV sound at a time through SDL's audio, kept safe across the SDK audio driver's subsystem restarts
// (app/sdl_sound.h).
#include "app/sdl_sound.h"

#include <SDL3/SDL.h>

namespace fm4 {

SDL_AudioStream* SdlSound::NewKeptStream(const SDL_AudioSpec& spec) {
  // Output in the input's format until a device it is bound to sets its own: a stream takes data only once both are
  // known.
  SDL_AudioStream* stream = SDL_CreateAudioStream(&spec, &spec);
  if (stream && !SDL_SetBooleanProperty(SDL_GetAudioStreamProperties(stream),
                                        SDL_PROP_AUDIOSTREAM_AUTO_CLEANUP_BOOLEAN, false)) {
    SDL_DestroyAudioStream(stream);
    stream = nullptr;
  }
  return stream;
}

bool SdlSound::Play(const void* wav, size_t size) {
  std::lock_guard lock(mutex_);
  StopLocked();
  if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
  SDL_AudioSpec spec{};
  Uint8* samples = nullptr;
  Uint32 length = 0;
  if (!SDL_LoadWAV_IO(SDL_IOFromConstMem(wav, size), true, &spec, &samples, &length)) return false;
  // A logical device of its own, open (not paused) from the start; the stream converts to the device's format once
  // bound.
  const SDL_AudioDeviceID device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
  SDL_AudioStream* stream = device ? NewKeptStream(spec) : nullptr;
  const bool ok = stream && SDL_PutAudioStreamData(stream, samples, int(length)) && SDL_FlushAudioStream(stream) &&
                  SDL_BindAudioStream(device, stream);
  SDL_free(samples);
  if (!ok) {
    SDL_DestroyAudioStream(stream);
    if (device) SDL_CloseAudioDevice(device);
    return false;
  }
  stream_ = stream;
  device_ = device;
  return true;
}

void SdlSound::Stop() {
  std::lock_guard lock(mutex_);
  StopLocked();
}

void SdlSound::StopLocked() {
  // Both still ours after a restart of SDL's audio: the stream was only unbound, and a closed device's id is never
  // reused (closing it again is a no-op).
  if (stream_) SDL_DestroyAudioStream(stream_);
  if (device_) SDL_CloseAudioDevice(device_);
  stream_ = nullptr;
  device_ = 0;
}

SDL_AudioStream* SdlSound::stream() const {
  std::lock_guard lock(mutex_);
  return stream_;
}

}  // namespace fm4
