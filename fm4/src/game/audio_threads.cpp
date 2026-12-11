// The game's sound threads above its other threads, its loading job workers below them
// (GitHub issue 29: the music stutters and falls behind when an event starts loading).
//
// On the Xbox 360 FM4 asks for a high priority for its sound threads (KeSetBasePriorityThread
// 16, the most any of its threads asks for), each on a hardware thread of its own. The SDK
// drops every guest priority request (ignore_thread_priorities, on by default, and left on:
// turned off it would map 16 to normal anyway (XThread::SetPriority raises only above 17),
// and it would apply the game's other requests too - five threads ask 16 or 17), so on a PC
// these threads ran at normal priority beside the loading threads. Only the threads named
// here change. When a load fills the processor, FMOD's mixer thread is not given it in time
// and the render-driver callback (0x82C61250) hands over the block it handed over 21 ms
// before (game\audio_repeat.h counts them). Measured on an 8-core PC held to 4 / 2 cores
// (Run-Benchmark -Affinity): 122-166 / 734 repeated blocks in a benchmark load at normal
// priority. At 4 cores, raising FMOD's mixer thread alone: 0; XAudio2's thread and the Audio
// Worker without it: 166; the XMA decoder alone: 122. All of this file and the SDK's part: 0
// in the load at 4 cores (three runs) and 0 at 2 cores. So, at each thread's own entry, once:
// - FMOD's mixer thread (FMOD mixes FM4's whole sound) and XAudio2's processing thread (it turns
//   FMOD's output into the frames the callback hands over): rex::audio::RaiseCurrentThreadForAudio
//   (Windows above normal + MMCSS "Audio"; Linux nice -10). The SDK raises its Audio Worker and XMA
//   Decoder threads the same way.
// - The game's job workers (0x8294BE88, five threads; busy while an event loads, four of them at
//   100 % of a core each on the benchmark's second loading page, idle in the replay): below normal
//   (rex::thread::LowerCurrentThreadPriority; Linux nice 5), so on a busy processor they give way.
//   Load and boot times measured the same with and without this (8 and 2 cores).
// Priorities only: no thread waits, sleeps or runs at another pace than before.
#include <atomic>
#include <cstring>

#include <rex/audio/thread_priority.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/thread.h>

REX_EXTERN(__imp__sub_82398F08);
REX_EXTERN(__imp__sub_82C5D758);
REX_EXTERN(__imp__sub_8294BE88);

// 0x82398F08: the entry of the game's thread class (r3 = its object). The creator (0x82B4FC00
// area) copies the thread's name to the object at +5 (256 characters) before the thread starts.
// FMOD's three threads start here: "FMOD mixer thread" (the game asks priority 16 for it),
// "FMOD stream thread" (2) and "FMOD file thread" (1). Only the mixer is raised: the stream and
// file threads fill buffers that hold far more than a block, and stay where the game put them.
REX_HOOK_RAW(sub_82398F08) {
  static constexpr char kMixer[] = "FMOD mixer thread";
  char name[sizeof(kMixer)] = {};
  std::memcpy(name, base + ctx.r3.u32 + 5, sizeof(name) - 1);
  if (std::strcmp(name, kMixer) == 0) {
    REXLOG_INFO("[audio] FMOD's mixer thread: {}", rex::audio::RaiseCurrentThreadForAudio());
  }
  __imp__sub_82398F08(ctx, base);
}

// 0x82C5D758: XAudio2's processing thread (the XAudio2 library at 0x82C4xxxx-0x82C7xxxx; it waits
// on the render-driver client's event at +40 and answers through +44).
REX_HOOK_RAW(sub_82C5D758) {
  REXLOG_INFO("[audio] XAudio2's thread: {}", rex::audio::RaiseCurrentThreadForAudio());
  __imp__sub_82C5D758(ctx, base);
}

// 0x8294BE88: the entry of the game's job workers (a queue under a critical section; the pool is
// made at 0x8294C8xx). Logged once for the pool.
REX_HOOK_RAW(sub_8294BE88) {
  const std::string result = rex::thread::LowerCurrentThreadPriority();
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXLOG_INFO("[loading] the game's job workers: {}", result);
  __imp__sub_8294BE88(ctx, base);
}
