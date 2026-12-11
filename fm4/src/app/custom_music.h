// The player's own music: a host-side player for the music folder
// picked in Setup, mixed into FM4's audio frames in menus and races (AUDIO > CUSTOM MUSIC), with FM4's
// own music stepped aside there. This header is what the in-game guide (MUSIC and SETTINGS pages) reads and
// controls. Every function is thread-safe and quick (no file access, no decoding): call it from the render / UI
// thread. Commands are queued to the player's own thread and take effect within a few milliseconds, so a Status()
// read right after a command may still show the state before it.
//
// With CUSTOM MUSIC OFF the player does nothing at all: no thread, no folder scan, FM4's music untouched. Status()
// then reports State::kOff, an empty list and no cover; the commands do nothing, but SetShuffle, SetRepeat,
// SetMusicVolume and SetWhere still change (and save) their settings.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fm4::custom_music {

// The player's state, as the player left it. kPlaying while the context's music is not wanted (a race with CUSTOM
// MUSIC on MENUS, the splash screens) stays kPlaying but is not heard and does not advance: see Status::active.
enum class State : uint8_t {
  kOff,      // CUSTOM MUSIC OFF, or the folder holds no playable song
  kStopped,  // STOP pressed (the song is back at its start), or not started yet
  kPlaying,
  kPaused,
};

// CUSTOM MUSIC (FM4's AUDIO page; the guide's SETTINGS page). It is OFF / ON: GetStatus
// reports kOff (OFF) or kMenusAndRaces (ON, menus and races); SetWhere(kOff) is OFF and any
// other value ON. kMenus and kRaces are no longer choices (kept for the enum's values).
enum class Where : uint8_t { kOff, kMenus, kRaces, kMenusAndRaces };

// REPEAT (the guide's MUSIC page): what follows a track that plays to its end. kOff = the
// next track, and after the list's last (with SHUFFLE: after one shuffled round) the music stops, back at the list's
// start; kTrack = the same track again; kPlaylist = round and round (the default). NEXT / PREVIOUS step to other
// tracks whatever it is. The button steps OFF > TRACK > PLAYLIST > OFF (NextRepeat).
enum class Repeat : uint8_t { kOff, kTrack, kPlaylist };
constexpr Repeat NextRepeat(Repeat r) {
  return r == Repeat::kOff ? Repeat::kTrack : r == Repeat::kTrack ? Repeat::kPlaylist : Repeat::kOff;
}

// MUSIC VOLUME: 0-10 steps (the guide's ten notched segments), 10 = full level. Only the player's own music.
constexpr int kMaxMusicVolume = 10;

struct Song {
  std::string title;   // UTF-8; the tag's title, else the file name without its extension
  std::string artist;  // UTF-8; the tag's artist, empty when the file has none
  uint32_t length_ms = 0;  // 0 when not known yet (the scan reads lengths in the background)
};

struct Status {
  State state = State::kOff;
  Where where = Where::kOff;
  // The game's current context (menu or race / replay) is one CUSTOM MUSIC covers: the player's music is heard (when
  // playing, and no movie plays) and FM4's own music is silent, whatever FM4's own music options say.
  bool active = false;
  bool shuffle = true;
  Repeat repeat = Repeat::kPlaylist;
  int music_volume = kMaxMusicVolume;  // 0..kMaxMusicVolume
  int index = -1;                      // the current song's index in Songs(), -1 = none
  Song song;                           // the current song (empty when index is -1)
  uint32_t position_ms = 0;            // playhead in the current song
  uint32_t song_count = 0;
  uint32_t songs_generation = 0;  // changes whenever Songs() would return something different (a scan, lengths)
  uint32_t cover_generation = 0;  // changes whenever Cover() would return something different
};

Status GetStatus();

// Every song of the folder, in the folder's order (file paths sorted, case-insensitively; shuffle does not change
// this list, only the play order). `generation`, when given, receives Status::songs_generation of this copy.
std::vector<Song> Songs(uint32_t* generation = nullptr);

// The current song's cover art (the file's embedded picture, else a cover.jpg / folder.jpg / front.jpg / cover.png
// / folder.png beside it): RGBA8, rows top-down, width * height * 4 bytes. False and empty when there is none.
// `generation` receives Status::cover_generation of this copy: re-read (and re-upload) only when it changes.
bool Cover(std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height, uint32_t* generation);

// Transport.
void Play();         // from the paused place, or the current song's start when stopped
void Pause();        // keeps the place
void TogglePause();  // Play when paused or stopped, Pause when playing
void Stop();         // ends the song and goes back to its start; Play starts it again
void Next();         // the next song in the play order (shuffled order with SHUFFLE on); keeps playing / paused
void Previous();     // the song before in the play order (the order is kept, shuffle included)
void PlayIndex(size_t index);  // plays Songs()[index] now; the play order continues from it

// Settings: applied at once and saved to the player's settings file.
void SetShuffle(bool on);
void SetRepeat(Repeat repeat);  // from the playing track's end on: it plays on, uncut
void SetMusicVolume(int steps);  // clamped to 0..kMaxMusicVolume
void SetWhere(Where where);

}  // namespace fm4::custom_music
