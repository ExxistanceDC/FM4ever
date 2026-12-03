// Press Start or A to skip selected movies (by default the Initial Experience welcome video narrated
// by Jeremy Clarkson, which the game itself never lets you skip). A is the pad's bottom face button
// as SDL reports it (Cross on a PlayStation pad); A added at the request.
//
// A skip is delivered as an early end of stream, so the game runs its own end-of-movie path and
// nothing downstream can tell a skipped movie from a finished one:
//
//   CWMVMovie::Update (vtable slot 7, 0x8298FB40) asks the XMediaFacade decoder for the next frame
//   through 0x82985E78 (facade export ordinal 6). When that returns kEndOfStream (0x16660026) the
//   update calls this->Stop() and posts system event 0xD with state 1 ("movie finished"), which is
//   what the Initial Experience flow waits for. Anything the game still has to load after the
//   movie is then waited for exactly as it would be after a natural end.
//
// Movie objects are named when they are created: the WMV provider's CanHandle (0x82985F48) sees
// the path, and the CWMVMovie init at 0x8298A738 runs next on the same thread with the new object.
// CWMVMovie fields used: +0x30 playing, +0x31 paused.
//
// ENHANCEMENTS > OPENING LOGO SOUND OFF (fm4_mute_intro_movies) plays the movies in
// fm4_muted_movies (the Turn 10 / Microsoft and Dolby logos) without sound, through the movie's
// own volume: CWMVMovie::SetVolume (vtable slot 29, 0x82986120) hands its f1 to the movie's audio
// voice at +0x0C (its vtable slot 12 with r5 = 0: IXAudio2Voice::SetVolume(volume,
// XAUDIO2_COMMIT_NOW)). CWMVMovie::Play (slot 9, 0x8298FE60) calls it with the audio manager's
// volume each time a movie starts, so a muted movie gets 0 there and every other movie (the
// attract movie, the Clarkson video) its own volume as before; nothing global changes, so the
// title screen and everything after sound as usual.
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>

#include "app/host_input.h"
#include "app/dev_tools.h"
#include "game/benchmark.h"
#include "game/guest_call.h"
#include "game/guest_debug.h"

REXCVAR_DEFINE_BOOL(fm4_movie_skip, true, "FM4",
                    "Press Start or A to skip the movies in fm4_skippable_movies");
REXCVAR_DEFINE_STRING(fm4_skippable_movies, "ie_welcome_video", "FM4",
                      "Comma-separated movie names (file name without extension) that Start / A skip; "
                      "'*' for every movie");
FM4_DEV_CVAR_BOOL(fm4_movie_autoskip, false, "FM4",
                  "Skip the movies in fm4_skippable_movies as soon as they play, without a press "
                  "(for test runs)");
REXCVAR_DEFINE_BOOL(fm4_mute_intro_movies, false, "FM4",
                    "Play the movies in fm4_muted_movies without sound (ENHANCEMENTS > OPENING LOGO "
                    "SOUND OFF); false = as on the Xbox 360");
REXCVAR_DEFINE_STRING(fm4_muted_movies, "t10_ms_combined,dolby_corona_intro", "FM4",
                      "Comma-separated movie names (file name without extension) that "
                      "fm4_mute_intro_movies plays without sound; '*' for every movie");

namespace {

constexpr uint32_t kEndOfStream = 0x16660026;  // XMediaFacade decode status at end of stream

std::mutex g_mutex;
std::unordered_map<uint32_t, std::string> g_movie_names;  // CWMVMovie* -> lower-case base name
uint32_t g_pending_skip = 0;                               // CWMVMovie* to end on its next decode
// Decode calls per movie and whether one returned a frame (status 0): a skip ends a movie only once it
// has a picture - ended before its first frame, the game kept drawing its empty YUV surface, a plain
// green screen, until the next scene (the benchmark autorun, test runs' autoskip).
struct DecodeState {
  uint32_t calls = 0;
  bool decoded = false;
};
std::unordered_map<uint32_t, DecodeState> g_decodes;  // CWMVMovie* -> its decodes
constexpr uint32_t kDecodesBeforeSkipAnyway = 30;    // no frame after this many calls: skip anyway

thread_local std::string t_last_opened_path;
thread_local uint32_t t_updating_movie = 0;

std::string MovieBaseName(std::string path) {
  for (auto& c : path) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  size_t slash = path.find_last_of("\\/:");
  if (slash != std::string::npos) path.erase(0, slash + 1);
  size_t dot = path.rfind('.');
  if (dot != std::string::npos) path.erase(dot);
  return path;
}

bool InList(const std::string& list, std::string_view name) {
  size_t pos = 0;
  while (pos <= list.size()) {
    size_t end = list.find(',', pos);
    if (end == std::string::npos) end = list.size();
    std::string_view entry(list.data() + pos, end - pos);
    while (!entry.empty() && entry.front() == ' ') entry.remove_prefix(1);
    while (!entry.empty() && entry.back() == ' ') entry.remove_suffix(1);
    if (entry == "*" || entry == name) return true;
    pos = end + 1;
  }
  return false;
}

bool IsSkippable(std::string_view name) {
  if (fm4::benchmark::AutorunMovies()) return true;  // fm4_benchmark_autorun: every movie
  return InList(REXCVAR_GET(fm4_skippable_movies), name);
}

bool SkipPending(uint32_t movie) {
  std::lock_guard lock(g_mutex);
  return g_pending_skip == movie;
}

std::string MovieName(uint32_t movie) {
  std::lock_guard lock(g_mutex);
  auto it = g_movie_names.find(movie);
  return it != g_movie_names.end() ? it->second : std::string();
}

}  // namespace

REX_EXTERN(__imp__sub_82985F48);
REX_EXTERN(__imp__sub_8298A738);
REX_EXTERN(__imp__sub_8298FB40);
REX_EXTERN(__imp__sub_82985E78);
REX_EXTERN(__imp__sub_82986120);

// CWMVMovieProvider::CanHandle(this, const char* path)
REX_HOOK_RAW(sub_82985F48) {
  t_last_opened_path = fm4::GuestString(base, ctx.r4.u32);
  __imp__sub_82985F48(ctx, base);
}

// CWMVMovie init (runs while a movie object is being created; r3 = the new CWMVMovie)
REX_HOOK_RAW(sub_8298A738) {
  const uint32_t movie = ctx.r3.u32;
  std::string name = MovieBaseName(t_last_opened_path);
  REXLOG_DEBUG("[fm4] movie {:08X} = '{}'", movie, name);
  {
    std::lock_guard lock(g_mutex);
    g_movie_names[movie] = std::move(name);
    g_decodes.erase(movie);
    if (g_pending_skip == movie) g_pending_skip = 0;
  }
  __imp__sub_8298A738(ctx, base);
}

namespace fm4::movies {
// When a movie last played (steady clock ticks; CWMVMovie::Update below).
std::atomic<int64_t> g_played_at{0};
// A movie is playing (one updated while playing within the last 200 ms): the title's attract
// movie hides the quit's B prompt. Any thread.
bool Playing() {
  const int64_t since = std::chrono::steady_clock::now().time_since_epoch().count() - g_played_at.load();
  return since < std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                     std::chrono::milliseconds(200)).count();
}
}  // namespace fm4::movies

// CWMVMovie::Update (vtable slot 7), once per frame per active movie.
REX_HOOK_RAW(sub_8298FB40) {
  const uint32_t movie = ctx.r3.u32;
  const bool playing = base[movie + 0x30] != 0 && base[movie + 0x31] == 0;
  if (playing) fm4::movies::g_played_at = std::chrono::steady_clock::now().time_since_epoch().count();
  if (playing && REXCVAR_GET(fm4_movie_skip)) {
    const std::string name = MovieName(movie);
    const bool autoskip = REXCVAR_GET(fm4_movie_autoskip) || fm4::benchmark::AutorunMovies();
    if (!name.empty() && IsSkippable(name) && !SkipPending(movie) &&
        (autoskip || fm4::host_input::ConsumeButtonPress(rex::input::X_INPUT_GAMEPAD_START |
                                                         rex::input::X_INPUT_GAMEPAD_A))) {
      REXLOG_INFO("[fm4] {}: skipping movie '{}'", autoskip ? "autoskip" : "Start / A pressed", name);
      std::lock_guard lock(g_mutex);
      g_pending_skip = movie;
    }
  }
  t_updating_movie = movie;
  __imp__sub_8298FB40(ctx, base);
  t_updating_movie = 0;
}

// Decode the next frame via XMediaFacade: report end of stream for a movie being skipped.
REX_HOOK_RAW(sub_82985E78) {
  const uint32_t movie = t_updating_movie;
  {
    std::lock_guard lock(g_mutex);
    const DecodeState& state = g_decodes[movie];
    if (g_pending_skip != 0 && g_pending_skip == movie &&
        (state.decoded || state.calls >= kDecodesBeforeSkipAnyway)) {
      g_pending_skip = 0;
      ctx.r3.u64 = kEndOfStream;
      return;
    }
  }
  __imp__sub_82985E78(ctx, base);
  std::lock_guard lock(g_mutex);
  DecodeState& state = g_decodes[movie];
  ++state.calls;
  if (!state.decoded && ctx.r3.u32 == 0) {
    state.decoded = true;
    REXLOG_INFO("[fm4] movie {:08X}: first frame after {} decode calls", movie, state.calls);
  }
}

// CWMVMovie::SetVolume(this, f1 = volume) (vtable slot 29): 0 for a muted movie. Logged, with the
// voice it reaches (+0x0C; 0 = no audio voice, the call does nothing), as evidence of the mute.
REX_HOOK_RAW(sub_82986120) {
  const uint32_t movie = ctx.r3.u32;
  if (REXCVAR_GET(fm4_mute_intro_movies)) {
    const std::string name = MovieName(movie);
    const uint32_t voice = fm4::guest::Load32(base, movie + 0x0C);
    if (!name.empty() && InList(REXCVAR_GET(fm4_muted_movies), name)) {
      REXLOG_INFO("[fm4] muted movie '{}' (volume {:.2f} -> 0, voice {:08X})", name, ctx.f1.f64,
                  voice);
      ctx.f1.f64 = 0.0;
    } else {
      REXLOG_INFO("[fm4] movie '{}' plays with sound (volume {:.2f}, voice {:08X})", name,
                  ctx.f1.f64, voice);
    }
  }
  __imp__sub_82986120(ctx, base);
}
