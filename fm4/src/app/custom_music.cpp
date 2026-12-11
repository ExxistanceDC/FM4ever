// The player's own music (app\custom_music.h for the guide, app\custom_music_host.h for the game, the
// core in app\music_player.h). The settings live in cvars saved to fm4.user.toml (ENHANCEMENTS > CUSTOM MUSIC, the
// guide's SHUFFLE, REPEAT and MUSIC VOLUME, Setup's music folder); at run time the values below are the truth, loaded
// from the cvars at start and whenever the settings change, and set straight by the guide.
#include "app/custom_music.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#endif

#include <rex/audio/downmix.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/custom_music_host.h"
#include "app/dev_tools.h"
#include "app/music_player.h"
#include "app/user_settings.h"

REXCVAR_DEFINE_INT32(fm4_custom_music, 0, "FM4",
                     "AUDIO > CUSTOM MUSIC: the player's own music in menus and races: 0 OFF, 3 ON (1 and 2, MENUS "
                     "and RACES once, read as ON). FM4's own music steps aside where it plays. OFF runs nothing")
    .range(0, 3);
REXCVAR_DEFINE_BOOL(fm4_custom_music_shuffle, true, "FM4",
                    "The guide's SHUFFLE: the player's own music in a shuffled order. No "
                    "Options row (the guide's MUSIC page sets it)");
REXCVAR_DEFINE_STRING(fm4_custom_music_repeat, "playlist", "FM4",
                      "The guide's REPEAT: what follows a track that plays to its end: off (the music stops "
                      "after the list's last track; with shuffle after one round), track (the same track "
                      "again) or playlist (round and round, the default). No Options row, as SHUFFLE");
REXCVAR_DEFINE_INT32(fm4_custom_music_volume, 8, "FM4",
                     "The guide's MUSIC VOLUME: the player's own music, 0-10; FM4's own volumes are "
                     "untouched")
    .range(0, 10);
REXCVAR_DEFINE_STRING(fm4_custom_music_folder, "", "FM4",
                      "The folder of the player's own music (Setup's music folder page), its subfolders "
                      "too: mp3, flac, ogg and wav. Empty = the system's Music folder");
FM4_DEV_CVAR_STRING(fm4_debug_custom_music, "", "FM4",
                    "Development: plays this folder's music everywhere (menus, races, replays, "
                    "start-up) whatever CUSTOM MUSIC says, FM4's own music stepped aside by "
                    "fm4_debug_custom_music_mute; empty = off");
FM4_DEV_CVAR_BOOL(fm4_debug_custom_music_report, false, "FM4",
                  "Development: log every 2 s what the player's music did to the audio frames: the state, the "
                  "context and gate, the gain, the frames mixed, the peak added and the frame's peak after it");
FM4_DEV_CVAR_INT32(fm4_debug_custom_music_mute, 3, "FM4",
                   "Development: how fm4_debug_custom_music steps FM4's music aside: 0 not at all, 1 the "
                   "Xbox 360's way (XMP: the system has the music), 2 the music levels at zero, 3 both");

namespace fm4::custom_music {
namespace {

// The level of the player's music at MUSIC VOLUME 10, against the game's own mix (a mastered song's peaks sit
// near full scale; FM4's own music plays well under it).
constexpr float kFullLevel = 0.5f;

std::mutex g_mutex;                         // g_player's life (not its use: the player locks itself)
std::shared_ptr<music::Player> g_player;    // null while CUSTOM MUSIC is OFF
std::atomic<music::Player*> g_mix_player{nullptr};  // the audio thread's view of g_player
std::atomic<bool> g_mixing{false};          // the audio thread is inside MixFrame

std::atomic<int> g_where{0};
std::atomic<bool> g_dev{false};
std::atomic<int> g_dev_mute{3};
std::atomic<bool> g_shuffle{true};
std::atomic<int> g_repeat{int(Repeat::kPlaylist)};
std::atomic<int> g_volume{8};
std::filesystem::path g_folder;  // g_mutex

std::atomic<bool> g_has_songs{false};       // the player's folder has songs (MixFrame)
std::atomic<int> g_context{int(Context::kNone)};
std::atomic<bool> g_held{false};
std::atomic<bool> g_movie{false};
std::atomic<float> g_level_menus{-1.0f};  // FM4's MENU MUSIC level, -1 not set yet
std::atomic<float> g_level_races{-1.0f};  // its IN RACE MUSIC level

std::filesystem::path FromUtf8(const std::string& text) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

// The system's Music folder, by the rule Setup shows it with (setup\core\src\music_folder.cpp SystemMusicFolder):
// Windows' known folder; on Linux XDG_MUSIC_DIR from the environment or user-dirs.dirs, else ~/Music.
std::filesystem::path SystemMusicFolder() {
#if defined(_WIN32)
  PWSTR path = nullptr;
  std::filesystem::path folder;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, KF_FLAG_DEFAULT, nullptr, &path)) && path) folder = path;
  CoTaskMemFree(path);
  return folder;
#else
  if (const char* xdg = std::getenv("XDG_MUSIC_DIR"); xdg && *xdg) return xdg;
  std::filesystem::path home;
  if (const char* h = std::getenv("HOME"); h && *h) home = h;
  std::filesystem::path config;
  if (const char* c = std::getenv("XDG_CONFIG_HOME"); c && *c) {
    config = c;
  } else if (!home.empty()) {
    config = home / ".config";
  }
  // user-dirs.dirs: XDG_MUSIC_DIR="$HOME/Music", as xdg-user-dirs writes it.
  if (!config.empty()) {
    std::ifstream f(config / "user-dirs.dirs", std::ios::binary);
    for (std::string line; std::getline(f, line);) {
      const size_t at = line.find("XDG_MUSIC_DIR=");
      if (at == std::string::npos || line.find_first_not_of(" \t") != at) continue;
      std::string v = line.substr(at + 14);
      if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
      if (v.rfind("$HOME", 0) == 0) {
        if (home.empty()) break;
        v = home.string() + v.substr(5);
      }
      if (!v.empty() && v.front() == '/') return v;
    }
  }
  return home.empty() ? std::filesystem::path() : home / "Music";
#endif
}

std::filesystem::path FolderSetting() {
  const std::string dev = REXCVAR_GET(fm4_debug_custom_music);
  if (!dev.empty()) return FromUtf8(dev);
  const std::string folder = REXCVAR_GET(fm4_custom_music_folder);
  return folder.empty() ? SystemMusicFolder() : FromUtf8(folder);
}

// REPEAT's saved words; anything else reads as the default, playlist.
Repeat RepeatOf(std::string_view text) {
  if (text == "off") return Repeat::kOff;
  if (text == "track") return Repeat::kTrack;
  return Repeat::kPlaylist;
}
const char* RepeatName(Repeat repeat) {
  return repeat == Repeat::kOff ? "off" : repeat == Repeat::kTrack ? "track" : "playlist";
}
music::Repeat PlayerRepeat(Repeat repeat) {
  return repeat == Repeat::kOff ? music::Repeat::kOff
         : repeat == Repeat::kTrack ? music::Repeat::kTrack
                                    : music::Repeat::kPlaylist;
}

std::shared_ptr<music::Player> PlayerRef() {
  std::lock_guard lock(g_mutex);
  return g_player;
}

// Starts or stops the player to match the settings (not the audio thread).
void Apply() {
  const bool dev = !REXCVAR_GET(fm4_debug_custom_music).empty();
  g_dev = dev;
  g_dev_mute = std::clamp(int(REXCVAR_GET(fm4_debug_custom_music_mute)), 0, 3);
  const bool on = dev || g_where.load() != 0;
  std::shared_ptr<music::Player> stopped;
  {
    std::lock_guard lock(g_mutex);
    if (!on) {
      if (g_player) {
        // The audio thread lets go of it first (it holds it for a frame at most).
        g_mix_player = nullptr;
        while (g_mixing.load()) std::this_thread::yield();
        stopped = std::move(g_player);
        g_has_songs = false;
        REXLOG_INFO("[music] custom music off: the player stops");
      }
    } else {
      const std::filesystem::path folder = FolderSetting();
      if (!g_player) {
        g_player = std::make_shared<music::Player>();
        g_player->SetShuffle(g_shuffle);
        g_player->SetRepeat(PlayerRepeat(Repeat(g_repeat.load())));
        g_player->Play();  // plays as soon as the folder's first song is ready
        g_folder.clear();
        REXLOG_INFO("[music] custom music on ({}): the player starts",
                    dev ? "the developer switch" : g_where == 1 ? "menus" : g_where == 2 ? "races" : "menus and races");
      }
      if (folder != g_folder) {
        g_folder = folder;
        g_player->SetFolder(folder);
        REXLOG_INFO("[music] music folder: {}", folder.empty() ? "(none)" : "set");
      }
      g_player->SetShuffle(g_shuffle);
      g_player->SetRepeat(PlayerRepeat(Repeat(g_repeat.load())));
      g_mix_player = g_player.get();
    }
  }
  stopped.reset();  // joins its threads, outside the lock
}

// CUSTOM MUSIC is OFF / ON since the player's ("move custom music to audio as on/off"): ON plays in menus
// and races; the earlier MENUS (1) and RACES (2) read as ON.
bool Covers(Context context) { return g_where != 0 && context != Context::kNone; }

float GameLevel(Context context) {
  return context == Context::kMenus ? g_level_menus.load() : context == Context::kRaces ? g_level_races.load() : -1;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The game's side.

void Initialize() {
  g_where = std::clamp(int(REXCVAR_GET(fm4_custom_music)), 0, 3);
  g_shuffle = REXCVAR_GET(fm4_custom_music_shuffle);
  g_repeat = int(RepeatOf(std::string(REXCVAR_GET(fm4_custom_music_repeat))));
  g_volume = std::clamp(int(REXCVAR_GET(fm4_custom_music_volume)), 0, kMaxMusicVolume);
  Apply();
}

void SettingsChanged() { Initialize(); }

bool Active() { return g_mix_player.load(std::memory_order_relaxed) != nullptr; }

bool Owns(Context context) {
  if (!Active()) return false;
  if (g_dev) return true;
  // FM4's XMPOverrideBackgroundMusic (Held) does not gate it: the title
  // calls it when the player leaves it for the mode select and gives
  // the music back only on its return (of the Xbox 360, not a state.
  if (context == Context::kNone || !Covers(context)) return false;
  // FM4's own MENU MUSIC / IN RACE MUSIC don't matter: CUSTOM
  // MUSIC alone decides, as the Xbox 360's soundtrack did.
  return g_has_songs.load(std::memory_order_relaxed);
}

bool OwnsNow() { return Owns(CurrentContext()); }

Context CurrentContext() { return Context(g_context.load(std::memory_order_relaxed)); }

void SetContext(Context context) { g_context.store(int(context), std::memory_order_relaxed); }

void NoteGameMusicLevel(Context context, float level) {
  (context == Context::kMenus ? g_level_menus : g_level_races).store(level, std::memory_order_relaxed);
}

void SetHeld(bool held) { g_held.store(held, std::memory_order_relaxed); }
bool Held() { return g_held.load(std::memory_order_relaxed); }
void SetMoviePlaying(bool playing) { g_movie.store(playing, std::memory_order_relaxed); }
float GameMusicLevel(Context context) { return GameLevel(context); }

bool StepAsideByXmp() { return !g_dev || (g_dev_mute & 1); }
bool StepAsideByLevel() { return !g_dev || (g_dev_mute & 2); }

bool MixFrame(float (*frame)[256]) {
  g_mixing.store(true);
  music::Player* player = g_mix_player.load();
  bool changed = false;
  if (player) {
    const int steps = g_volume.load(std::memory_order_relaxed);
    const float level = float(steps) / float(kMaxMusicVolume);
    const float gain = kFullLevel * level * level;
    // The developer switch plays everywhere, the start-up screens included.
    const bool audible = g_dev ? true : OwnsNow() && !g_movie.load(std::memory_order_relaxed);
    g_has_songs.store(player->HasSongs(), std::memory_order_relaxed);
    if (REXCVAR_GET(fm4_debug_custom_music_report)) {
      // What the mix did to this frame: the music's own peak (after minus before) and the front channels' peak.
      static float before[2][256];
      std::copy_n(frame[0], 256, before[0]);
      std::copy_n(frame[1], 256, before[1]);
      player->Mix(frame[0], frame[1], 256, gain, audible);
      static uint64_t frames = 0, mixed = 0;
      static float added = 0.0f, peak = 0.0f;
      static auto since = std::chrono::steady_clock::now();
      bool any = false;
      for (int c = 0; c < 2; ++c) {
        for (int i = 0; i < 256; ++i) {
          const float d = std::fabs(frame[c][i] - before[c][i]);
          any = any || d > 0.0f;
          added = std::max(added, d);
          peak = std::max(peak, std::fabs(frame[c][i]));
        }
      }
      ++frames;
      if (any) ++mixed;
      const auto now = std::chrono::steady_clock::now();
      if (now - since >= std::chrono::seconds(2)) {
        const music::PlayerStatus s = player->Status();
        static const char* const kStates[] = {"empty", "stopped", "playing", "paused"};
        REXLOG_INFO(
            "[music] report: {} song {} at {} ms, {} buffered; where {}, context {}, owns {}, movie {}, held {}, FM4 "
            "levels menu {:.2f} race {:.2f}; volume {} -> gain {:.3f}, now {:.3f}; {} of {} frames mixed, peak "
            "added {:.4f}, front peak after {:.4f}; output gain {:.2f}",
            kStates[int(s.state)], s.index, s.position_ms, s.buffered, g_where.load(), int(CurrentContext()),
            OwnsNow(), g_movie.load(), g_held.load(), g_level_menus.load(), g_level_races.load(), steps, gain,
            s.gain, mixed, frames, added, peak, rex::audio::GetOutputGain());
        since = now;
        frames = mixed = 0;
        added = peak = 0.0f;
      }
    } else {
      player->Mix(frame[0], frame[1], 256, gain, audible);
    }
    changed = true;
  }
  g_mixing.store(false);
  return changed;
}

// ---------------------------------------------------------------------------------------------------------------
// The guide's side.

Status GetStatus() {
  Status s;
  s.where = g_where.load() ? Where::kMenusAndRaces : Where::kOff;
  s.shuffle = g_shuffle;
  s.repeat = Repeat(g_repeat.load());
  s.music_volume = g_volume;
  std::shared_ptr<music::Player> player = PlayerRef();
  if (!player) return s;
  const music::PlayerStatus p = player->Status();
  s.active = OwnsNow();
  s.song_count = p.song_count;
  s.songs_generation = p.songs_generation;
  s.cover_generation = p.cover_generation;
  switch (p.state) {
    case music::PlayState::kEmpty:
      s.state = State::kOff;
      break;
    case music::PlayState::kStopped:
      s.state = State::kStopped;
      break;
    case music::PlayState::kPlaying:
      s.state = State::kPlaying;
      break;
    case music::PlayState::kPaused:
      s.state = State::kPaused;
      break;
  }
  s.index = p.index;
  s.position_ms = p.position_ms;
  if (p.index >= 0) {
    const music::Track track = player->Current();
    s.song.title = track.title;
    s.song.artist = track.artist;
    s.song.length_ms = track.length_ms;
  }
  return s;
}

std::vector<Song> Songs(uint32_t* generation) {
  std::vector<Song> songs;
  std::shared_ptr<music::Player> player = PlayerRef();
  if (!player) {
    if (generation) *generation = 0;
    return songs;
  }
  for (const music::Track& t : player->Songs(generation)) songs.push_back({t.title, t.artist, t.length_ms});
  return songs;
}

bool Cover(std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height, uint32_t* generation) {
  std::shared_ptr<music::Player> player = PlayerRef();
  if (!player) {
    if (rgba) rgba->clear();
    if (width) *width = 0;
    if (height) *height = 0;
    if (generation) *generation = 0;
    return false;
  }
  return player->Cover(rgba, width, height, generation);
}

void Play() {
  if (auto p = PlayerRef()) p->Play();
}
void Pause() {
  if (auto p = PlayerRef()) p->Pause();
}
void TogglePause() {
  if (auto p = PlayerRef()) p->TogglePause();
}
void Stop() {
  if (auto p = PlayerRef()) p->Stop();
}
void Next() {
  if (auto p = PlayerRef()) p->Next();
}
void Previous() {
  if (auto p = PlayerRef()) p->Previous();
}
void PlayIndex(size_t index) {
  if (auto p = PlayerRef()) p->PlayIndex(index);
}

void SetShuffle(bool on) {
  g_shuffle = on;
  if (auto p = PlayerRef()) p->SetShuffle(on);
  settings::SaveValue("fm4_custom_music_shuffle", on ? "true" : "false", true);
}

void SetRepeat(Repeat repeat) {
  g_repeat = int(repeat);
  if (auto p = PlayerRef()) p->SetRepeat(PlayerRepeat(repeat));
  settings::SaveValue("fm4_custom_music_repeat", RepeatName(repeat), true);
}

void SetMusicVolume(int steps) {
  steps = std::clamp(steps, 0, kMaxMusicVolume);
  g_volume = steps;
  settings::SaveValue("fm4_custom_music_volume", std::to_string(steps), true);
}

bool On() { return g_where.load() != 0; }

void PreviewOn(bool on) {
  g_where = on ? 3 : 0;
  Apply();
}

void SaveOn() { settings::SaveValue("fm4_custom_music", On() ? "3" : "0", true); }

void SetWhere(Where where) {
  const int value = where == Where::kOff ? 0 : 3;  // OFF / ON: any other choice is ON
  g_where = value;
  Apply();
  settings::SaveValue("fm4_custom_music", std::to_string(value), true);
}

}  // namespace fm4::custom_music
