// The custom-music player's core: a folder's songs (scanned on a
// worker, tags and lengths read in parallel), a play order (in folder order, or shuffled with the order kept for
// PREVIOUS), one decode thread that decodes and resamples to 48 kHz stereo into a ring buffer ahead of the playhead,
// songs back to back without a gap, and the audio thread's Mix that adds the ring's frames to the game's frame.
// Knows nothing of the game: app\custom_music.cpp drives it.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "app/music_codecs.h"
#include "app/music_resample.h"

namespace fm4::music {

constexpr uint32_t kOutputRate = 48000;

struct Track {
  std::filesystem::path path;
  std::string title;   // UTF-8: the tag's, else the file name's
  std::string artist;  // UTF-8, empty when unknown
  uint32_t length_ms = 0;
  bool bad = false;  // could not be played
};

enum class PlayState : uint8_t { kEmpty, kStopped, kPlaying, kPaused };

// What follows a song that plays to its end (NEXT / PREVIOUS step through the order whatever it is):
// kOff = the next song, and after the last one (with shuffle: the shuffled round's last) the player stops, back at
// the list's start; kTrack = the same song again from its first sample; kPlaylist = the next song, round and round.
enum class Repeat : uint8_t { kOff, kTrack, kPlaylist };

struct PlayerStatus {
  PlayState state = PlayState::kEmpty;
  bool scanning = false;
  bool shuffle = false;
  Repeat repeat = Repeat::kPlaylist;
  int index = -1;  // the song at the playhead, in the folder's order
  uint32_t position_ms = 0;
  uint32_t song_count = 0;
  uint32_t songs_generation = 0;
  uint32_t cover_generation = 0;
  float gain = 0.0f;         // the level the playhead plays at now (ramping), for the diagnostic report
  uint64_t buffered = 0;     // frames decoded ahead of the playhead
};

class Player {
 public:
  // `seed` fixes the shuffle (tests); 0 = a random one.
  explicit Player(uint64_t seed = 0);
  ~Player();
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // The songs of `folder` and its subfolders (scanned anew, on the thread). Stopped until Play.
  void SetFolder(const std::filesystem::path& folder);
  void SetShuffle(bool on);
  // Applies at the playing song's end: the song plays on, what was decoded after it follows the new rule.
  void SetRepeat(Repeat repeat);
  // Starts playing as soon as the folder's first song can play.
  void Play();
  void Pause();
  void TogglePause();
  void Stop();
  void Next();
  void Previous();
  void PlayIndex(size_t index);

  // The audio thread: adds up to `count` frames of music times `gain` into `left` / `right` when `audible`
  // (the music is wanted where the game is); otherwise holds the place. A change of either is ramped over ~20 ms.
  // The frames are 48 kHz. Never blocks on I/O or decoding; an empty buffer adds nothing.
  void Mix(float* left, float* right, size_t count, float gain, bool audible);

  PlayerStatus Status() const;
  // The folder has songs (lock-free; any thread).
  bool HasSongs() const { return has_songs_.load(std::memory_order_relaxed); }
  Track Current() const;  // the song at the playhead (empty without one)
  std::vector<Track> Songs(uint32_t* generation) const;
  // The playing song's cover, RGBA (max 256 x 256).
  bool Cover(std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height, uint32_t* generation) const;

  // Tests: waits until the scan is done (true) or `ms` passed.
  bool WaitScanned(int ms) const;
  // Tests: waits until the ring holds at least `frames` frames (or the song list ended), up to `ms`.
  bool WaitBuffered(size_t frames, int ms) const;

 private:
  struct Marker {
    uint64_t at;           // the ring's absolute frame where the song starts
    int track;             // library index
    uint64_t first_frame;  // the song's own 48 kHz frame at `at`
    int order_pos;         // its place in order_
  };
  // What the decode thread does next: kJump / kRestart open the song at play_pos_ from its start (the ring goes),
  // kReorder keeps the playing song and drops what was decoded after it (SHUFFLE or REPEAT changed).
  enum class Request : uint8_t { kNone, kReorder, kRestart, kJump };

  void Run();
  void Scan(std::filesystem::path folder, uint64_t generation);
  void OpenTrack();                 // decode thread, mutex not held: the song at decode_pos_
  void Flush(bool fade);            // mutex held: drops the ring and its markers (10 ms faded out when `fade`)
  void BuildOrder(int keep_track);  // mutex held
  int NextPos(int order_pos);       // mutex held
  int PrevPos(int order_pos);       // mutex held
  int AfterEnd(int order_pos);      // mutex held: the order place after a song that played to its end, -1 = stop
  void EndOfList();                 // mutex held: the playhead passed the last song with REPEAT OFF
  int TrackAt(int order_pos);       // mutex held; extends a shuffled order as needed
  void LoadCover(int track);        // decode thread, mutex not held
  void PopMarkers();                // mutex held: the markers the playhead passed

  static constexpr size_t kRingFrames = 24000;  // 0.5 s ahead

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  mutable std::condition_variable changed_;
  std::thread thread_;
  bool quit_ = false;

  // The library (mutex_).
  std::filesystem::path folder_;
  uint64_t folder_generation_ = 0;  // a new folder: the scan's results for an older one are dropped
  bool folder_changed_ = false;
  bool scanning_ = false;
  std::vector<Track> tracks_;
  uint32_t songs_generation_ = 0;
  std::atomic<bool> has_songs_{false};

  // The play order (mutex_).
  bool shuffle_ = false;
  Repeat repeat_ = Repeat::kPlaylist;
  std::vector<int> order_;
  int play_pos_ = 0;    // order_ index at the playhead
  int decode_pos_ = 0;  // order_ index being decoded (play_pos_, or the next song once the playing one is decoded)
  // A shuffled round the decode thread dealt ahead of the playhead (the order's length before it; -1 none): REPEAT
  // OFF set before the playhead reaches it takes it back, so the list still ends with the round that plays.
  int dealt_ahead_ = -1;
  bool list_ended_ = false;  // REPEAT OFF: the list's last song is all decoded, nothing follows it
  std::mt19937_64 random_;
  PlayState state_ = PlayState::kEmpty;
  Request request_ = Request::kNone;
  bool want_play_ = false;
  int failures_ = 0;  // songs in a row that could not be opened
  int skip_dir_ = 1;  // a song that cannot be opened is skipped this way (-1 after PREVIOUS)

  // The ring (mutex_): stereo frames at 48 kHz; read_ / write_ count frames from the start.
  std::vector<float> ring_;
  uint64_t read_ = 0, write_ = 0;
  std::deque<Marker> markers_;
  uint64_t fading_until_ = 0;  // a cut song's faded-out frames end here (Flush)
  bool cut_pending_ = false;   // after them the level drops at once when the music is not wanted

  // The playhead's gain (mutex_; the audio thread).
  float gain_now_ = 0.0f;

  // The cover (mutex_).
  int cover_track_ = -1;  // the track the cover belongs to (-1 none loaded)
  std::vector<uint8_t> cover_;
  uint32_t cover_width_ = 0, cover_height_ = 0;
  uint32_t cover_generation_ = 0;

  // Decode thread only.
  std::unique_ptr<Decoder> decoder_;
  Resampler resampler_;
  int decoder_track_ = -1;
  bool source_ended_ = false;  // the decoder gave its last frames; the resampler may still hold some
  // Folder pictures already decoded (decode thread only): one decode for an album's songs.
  struct FolderCover {
    std::vector<uint8_t> rgba;  // empty: the folder has none
    uint32_t width = 0, height = 0;
  };
  std::map<std::filesystem::path, FolderCover> folder_covers_;
};

}  // namespace fm4::music
