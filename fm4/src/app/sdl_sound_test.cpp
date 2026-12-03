// Unit test of the Linux build's SDL sounds across a restart of SDL's audio subsystem (app/sdl_sound.h), as the SDK's
// audio driver restarts it to recover an endpoint (SDK patch 0168). Runs on Windows too, against the SDK's SDL:
//   cmake --build out\fm4 --target fm4_sdl_sound_test
//   out\fm4\fm4_sdl_sound_test.exe                      (exit code 0 = every case passed)
// The cases that play need an audio endpoint (the default playback device); they play 50 ms of silence. Without one
// they are skipped and said so. A stream is checked through its properties id only once SDL may have freed it: SDL
// destroys a stream's properties with the stream, and an id is never reused.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <SDL3/SDL.h>

#include "app/sdl_sound.h"

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok    " : "FAILED", what);
  if (!ok) ++g_failed;
}

constexpr const char* kMarker = "fm4.test.marker";

// Marks a live stream; Marked() then says whether SDL still has it.
SDL_PropertiesID Mark(SDL_AudioStream* stream) {
  const SDL_PropertiesID props = stream ? SDL_GetAudioStreamProperties(stream) : 0;
  if (props) SDL_SetBooleanProperty(props, kMarker, true);
  return props;
}
bool Marked(SDL_PropertiesID props) { return props && SDL_GetBooleanProperty(props, kMarker, false); }

void Report() {
  if (g_failed) {
    std::printf("%d FAILED\n", g_failed);
  } else {
    std::printf("all passed\n");
  }
}

// The SDK audio driver's recovery (SDLAudioDriver::WatchRebuild): SDL's audio subsystem quit and started again.
bool RestartAudio() {
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
  return SDL_InitSubSystem(SDL_INIT_AUDIO);
}

// A WAV file of 50 ms of silence: 16-bit mono, 48 kHz.
std::vector<uint8_t> SilentWav() {
  const uint32_t rate = 48000, samples = rate / 20, data = samples * 2;
  std::vector<uint8_t> wav(44 + data, 0);
  auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&wav[at], &v, 4); };
  auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&wav[at], &v, 2); };
  std::memcpy(&wav[0], "RIFF", 4);
  put32(4, 36 + data);
  std::memcpy(&wav[8], "WAVEfmt ", 8);
  put32(16, 16);
  put16(20, 1);  // PCM
  put16(22, 1);  // mono
  put32(24, rate);
  put32(28, rate * 2);
  put16(32, 2);
  put16(34, 16);
  std::memcpy(&wav[36], "data", 4);
  put32(40, data);
  return wav;
}

}  // namespace

int main() {
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    std::printf("FAILED: SDL audio: %s\n", SDL_GetError());
    return 1;
  }
  std::printf("SDL %d.%d.%d, audio driver %s\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION,
              SDL_GetCurrentAudioDriver());

  // A kept stream (no device needed) outlives a restart; destroying it afterwards is ours to do.
  {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 48000};
    SDL_AudioStream* kept = fm4::SdlSound::NewKeptStream(spec);
    const SDL_PropertiesID props = Mark(kept);
    Check(kept && Marked(props), "a kept stream is made");
    Check(RestartAudio(), "SDL's audio restarts");
    Check(Marked(props), "a kept stream outlives the restart");
    Check(SDL_PutAudioStreamData(kept, SilentWav().data() + 44, 64), "the kept stream still takes data");
    SDL_DestroyAudioStream(kept);
    Check(!Marked(props), "the kept stream is gone once destroyed");
  }

  const std::vector<uint8_t> wav = SilentWav();
  const SDL_AudioDeviceID probe = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
  if (!probe) {
    std::printf("skipped: no audio endpoint (%s): the cases that play\n", SDL_GetError());
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    Report();
    return g_failed ? 1 : 0;
  }
  SDL_CloseAudioDevice(probe);

  // The control: a stream from SDL_OpenAudioDeviceStream (the old code's) is freed by the restart.
  {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 1, 48000};
    SDL_AudioStream* simple = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    const SDL_PropertiesID props = Mark(simple);
    Check(Marked(props), "control: a device stream is opened");
    Check(RestartAudio(), "SDL's audio restarts");
    Check(!Marked(props), "control: SDL frees a device stream on the restart (a kept pointer would be stale)");
  }

  // A sound playing through a restart, then the next sound and a stop.
  {
    fm4::SdlSound sound;
    Check(sound.Play(wav.data(), wav.size()), "a sound plays");
    const SDL_PropertiesID first = Mark(sound.stream());
    Check(Marked(first), "the sound's stream is held");
    Check(RestartAudio(), "SDL's audio restarts while it plays");
    Check(Marked(first), "the sound's stream outlives the restart");

    // The driver's own stream, opened after the restart: the next sound's clean-up (destroying the old stream,
    // closing its old device) must leave it alone.
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, 48000};
    SDL_AudioStream* driver = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    const SDL_PropertiesID driver_props = Mark(driver);
    Check(Marked(driver_props), "the driver's stream opens after the restart");

    Check(sound.Play(wav.data(), wav.size()), "the next sound plays after the restart");
    Check(!Marked(first), "the first sound's stream is destroyed by the next sound");
    const SDL_PropertiesID second = Mark(sound.stream());
    Check(Marked(second), "the next sound's stream is held");
    Check(Marked(driver_props) && SDL_GetAudioStreamDevice(driver) != 0,
          "the driver's stream and device are untouched");

    Check(RestartAudio() && RestartAudio(), "SDL's audio restarts twice");
    sound.Stop();
    Check(!Marked(second) && !sound.stream(), "a stop after two restarts destroys the stream");
    sound.Stop();
    Check(!sound.stream(), "a stop with nothing playing is a no-op");

    // A sound held while SDL's audio is down, stopped then; the next sound starts SDL's audio itself.
    Check(sound.Play(wav.data(), wav.size()), "a sound plays");
    const SDL_PropertiesID third = Mark(sound.stream());
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    Check(!SDL_WasInit(SDL_INIT_AUDIO) && Marked(third), "the sound's stream outlives SDL's audio going down");
    sound.Stop();
    Check(!Marked(third), "a stop with SDL's audio down destroys the stream");
    Check(sound.Play(wav.data(), wav.size()) && SDL_WasInit(SDL_INIT_AUDIO), "a sound starts SDL's audio itself");
    sound.Stop();
    Check(!sound.stream(), "stopped");
  }

  // The subsystem's references: the last sound's own start plus the one this test started.
  while (SDL_WasInit(SDL_INIT_AUDIO)) SDL_QuitSubSystem(SDL_INIT_AUDIO);
  Report();
  return g_failed ? 1 : 0;
}
