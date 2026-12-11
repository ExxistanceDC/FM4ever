// The custom-music player's core (app\music_player.h).
#include "app/music_player.h"

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <system_error>

#include "app/music_tags.h"

namespace fm4::music {
namespace {

constexpr size_t kChunkFrames = 2048;   // source frames decoded at a time
constexpr size_t kFadeFrames = 480;     // 10 ms faded out when a song is cut short (a jump or STOP while heard)
constexpr float kRampPerSample = 1.0f / 960.0f;  // the playhead's gain moves at most this far a sample (20 ms 0-1)
constexpr uint32_t kCoverSide = 256;

std::wstring SortKey(const std::filesystem::path& path) {
  std::wstring key = path.wstring();
  for (wchar_t& c : key) c = wchar_t(std::towlower(c));
  return key;
}

}  // namespace

Player::Player(uint64_t seed) : random_(seed ? seed : std::random_device{}()) {
  ring_.assign(kRingFrames * 2, 0.0f);
  thread_ = std::thread([this] { Run(); });
}

Player::~Player() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    ++folder_generation_;  // a scan in progress stops
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
}

// ---------------------------------------------------------------------------------------------------------------
// Commands (any thread).

void Player::SetFolder(const std::filesystem::path& folder) {
  {
    std::lock_guard lock(mutex_);
    folder_ = folder;
    ++folder_generation_;
    folder_changed_ = true;
  }
  wake_.notify_all();
}

void Player::SetShuffle(bool on) {
  {
    std::lock_guard lock(mutex_);
    if (shuffle_ == on) return;
    shuffle_ = on;
    if (tracks_.empty() || order_.empty()) return;
    const int current = TrackAt(play_pos_);
    BuildOrder(current);
    // The playing song stays; what was decoded after it follows the new order.
    if (request_ == Request::kNone) request_ = Request::kReorder;
  }
  wake_.notify_all();
}

void Player::SetRepeat(Repeat repeat) {
  {
    std::lock_guard lock(mutex_);
    if (repeat_ == repeat) return;
    repeat_ = repeat;
    if (tracks_.empty() || order_.empty()) return;
    // The playing song plays on; what was decoded after it is decided again by the new rule.
    if (request_ == Request::kNone) request_ = Request::kReorder;
  }
  wake_.notify_all();
}

void Player::Play() {
  std::lock_guard lock(mutex_);
  want_play_ = true;
  if (state_ == PlayState::kStopped || state_ == PlayState::kPaused) state_ = PlayState::kPlaying;
  if (failures_ >= int(tracks_.size()) && !tracks_.empty()) {
    failures_ = 0;  // every song failed before: try again
    request_ = Request::kJump;
    wake_.notify_all();
  }
}

void Player::Pause() {
  std::lock_guard lock(mutex_);
  want_play_ = false;
  if (state_ == PlayState::kPlaying) state_ = PlayState::kPaused;
}

void Player::TogglePause() {
  bool play;
  {
    std::lock_guard lock(mutex_);
    play = state_ != PlayState::kPlaying;
  }
  if (play) {
    Play();
  } else {
    Pause();
  }
}

void Player::Stop() {
  {
    std::lock_guard lock(mutex_);
    want_play_ = false;
    if (state_ == PlayState::kEmpty) return;
    state_ = PlayState::kStopped;
    request_ = Request::kRestart;
  }
  wake_.notify_all();
}

void Player::Next() {
  {
    std::lock_guard lock(mutex_);
    if (tracks_.empty()) return;
    play_pos_ = NextPos(play_pos_);
    if (play_pos_ >= dealt_ahead_) dealt_ahead_ = -1;  // the round dealt ahead is the playing one now
    skip_dir_ = 1;
    request_ = Request::kJump;
  }
  wake_.notify_all();
}

void Player::Previous() {
  {
    std::lock_guard lock(mutex_);
    if (tracks_.empty()) return;
    play_pos_ = PrevPos(play_pos_);
    skip_dir_ = -1;
    request_ = Request::kJump;
  }
  wake_.notify_all();
}

void Player::PlayIndex(size_t index) {
  {
    std::lock_guard lock(mutex_);
    if (index >= tracks_.size()) return;
    if (shuffle_) {
      // The order so far stays (PREVIOUS goes back through it); the chosen song next, then the rest shuffled.
      order_.resize(size_t(play_pos_) + 1);
      order_.push_back(int(index));
      std::vector<int> rest;
      for (int i = 0; i < int(tracks_.size()); ++i) {
        if (i != int(index)) rest.push_back(i);
      }
      std::shuffle(rest.begin(), rest.end(), random_);
      order_.insert(order_.end(), rest.begin(), rest.end());
      play_pos_ += 1;
      dealt_ahead_ = -1;  // a round from the chosen song replaces whatever was dealt after the playing one
    } else {
      play_pos_ = int(index);
    }
    want_play_ = true;
    if (state_ != PlayState::kEmpty) state_ = PlayState::kPlaying;
    skip_dir_ = 1;
    request_ = Request::kJump;
  }
  wake_.notify_all();
}

// ---------------------------------------------------------------------------------------------------------------
// The order (mutex_ held).

void Player::BuildOrder(int keep_track) {
  const int n = int(tracks_.size());
  order_.clear();
  dealt_ahead_ = -1;
  if (!shuffle_) {
    for (int i = 0; i < n; ++i) order_.push_back(i);
    play_pos_ = keep_track >= 0 && keep_track < n ? keep_track : 0;
    return;
  }
  std::vector<int> rest;
  for (int i = 0; i < n; ++i) {
    if (i != keep_track) rest.push_back(i);
  }
  std::shuffle(rest.begin(), rest.end(), random_);
  if (keep_track >= 0 && keep_track < n) order_.push_back(keep_track);
  order_.insert(order_.end(), rest.begin(), rest.end());
  play_pos_ = 0;
}

int Player::NextPos(int pos) {
  const int n = int(tracks_.size());
  if (n == 0) return 0;
  return shuffle_ ? pos + 1 : (pos + 1) % n;
}

int Player::PrevPos(int pos) {
  const int n = int(tracks_.size());
  if (n == 0) return 0;
  return shuffle_ ? std::max(0, pos - 1) : (pos + n - 1) % n;
}

int Player::AfterEnd(int pos) {
  switch (repeat_) {
    case Repeat::kTrack:
      return pos;
    case Repeat::kOff: {
      // The list's last song (shuffled: the dealt order's last, one round from the start or the chosen song).
      const size_t end = shuffle_ ? order_.size() : tracks_.size();
      return size_t(pos) + 1 < end ? NextPos(pos) : -1;
    }
    case Repeat::kPlaylist:
      break;
  }
  return NextPos(pos);
}

void Player::EndOfList() {
  // As STOP, at the list's start: the first song in order, or with shuffle a new round (PREVIOUS still goes back
  // through the round heard). The place reads the song's start at once.
  list_ended_ = false;
  want_play_ = false;
  state_ = PlayState::kStopped;
  if (shuffle_) {
    play_pos_ = int(order_.size());
    TrackAt(play_pos_);
  } else {
    play_pos_ = 0;
  }
  dealt_ahead_ = -1;
  skip_dir_ = 1;
  request_ = Request::kRestart;
  wake_.notify_all();
}

int Player::TrackAt(int pos) {
  const int n = int(tracks_.size());
  if (n == 0) return -1;
  if (!shuffle_) return order_.empty() ? pos % n : order_[size_t(pos % n)];
  // A round dealt for the decode thread's next song, ahead of the playhead: remembered for REPEAT OFF.
  if (size_t(pos) >= order_.size() && pos > play_pos_ && dealt_ahead_ <= play_pos_) dealt_ahead_ = int(order_.size());
  while (size_t(pos) >= order_.size()) {
    // A shuffled order runs on with another round, not starting with the song that just ended.
    std::vector<int> round(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) round[size_t(i)] = i;
    std::shuffle(round.begin(), round.end(), random_);
    if (n > 1 && !order_.empty() && round.front() == order_.back()) std::swap(round.front(), round.back());
    order_.insert(order_.end(), round.begin(), round.end());
  }
  return order_[size_t(pos)];
}

void Player::Flush(bool fade) {
  // A song cut off while heard fades out over its next 10 ms instead of stopping dead.
  size_t keep = 0;
  if (fade) {
    keep = size_t(std::min<uint64_t>(write_ - read_, kFadeFrames));
    for (size_t i = 0; i < keep; ++i) {
      const float g = 1.0f - float(i + 1) / float(keep);
      const size_t at = size_t((read_ + i) % kRingFrames) * 2;
      ring_[at] *= g;
      ring_[at + 1] *= g;
    }
  }
  write_ = read_ + keep;
  while (!markers_.empty() && markers_.back().at > read_) markers_.pop_back();  // songs not reached yet go
  if (!keep) markers_.clear();
  fading_until_ = write_;
  cut_pending_ = true;
}

// ---------------------------------------------------------------------------------------------------------------
// The decode thread.

void Player::OpenTrack() {
  int track;
  int pos;
  std::filesystem::path path;
  {
    std::lock_guard lock(mutex_);
    pos = decode_pos_;
    track = TrackAt(pos);
    if (track < 0) return;
    path = tracks_[size_t(track)].path;
  }
  std::unique_ptr<Decoder> decoder = OpenDecoder(path);
  std::lock_guard lock(mutex_);
  if (request_ != Request::kNone || folder_changed_ || quit_ || decode_pos_ != pos) return;  // a command decides
  if (!decoder) {
    tracks_[size_t(track)].bad = true;
    ++failures_;
    ++songs_generation_;
    // The playhead skips a song that cannot be played when it is waiting for it.
    // It skips the way the player was going: back after PREVIOUS (forward again from a shuffled order's start).
    const bool at_playhead = decode_pos_ == play_pos_;  // a jump's song (a playing song's next is ahead of it)
    if (at_playhead && skip_dir_ < 0 && PrevPos(decode_pos_) == decode_pos_) skip_dir_ = 1;
    if (!at_playhead && repeat_ == Repeat::kOff) {
      // Coming after a song that played to its end: with REPEAT OFF the list may end here.
      const int next = AfterEnd(decode_pos_);
      if (next < 0) {
        list_ended_ = true;
      } else {
        decode_pos_ = next;
      }
      return;
    }
    decode_pos_ = at_playhead && skip_dir_ < 0 ? PrevPos(decode_pos_) : NextPos(decode_pos_);
    if (at_playhead) play_pos_ = decode_pos_;
    return;
  }
  failures_ = 0;
  decoder_ = std::move(decoder);
  decoder_track_ = track;
  source_ended_ = false;
  resampler_.Reset(decoder_->rate(), kOutputRate);
  markers_.push_back({write_, track, 0, pos});
  changed_.notify_all();
}

void Player::Run() {
  std::vector<float> source;
  std::vector<float> stereo(kChunkFrames * 2);
  std::vector<float> out;
  std::thread scanner;
  std::unique_lock lock(mutex_);
  // Closes the decoder without the mutex (a file close can take a moment).
  auto close_decoder = [&] {
    std::unique_ptr<Decoder> old = std::move(decoder_);
    decoder_track_ = -1;
    source_ended_ = false;
    lock.unlock();
    old.reset();
    lock.lock();
  };
  // The song after the one at `pos` once that one has played to its end; with REPEAT OFF after the list's last,
  // nothing: the playhead stops at the end of what is in the ring (Mix).
  auto after_end = [&](int pos) {
    const int next = AfterEnd(pos);
    if (next < 0) {
      list_ended_ = true;
      decode_pos_ = pos;
    } else {
      decode_pos_ = next;
    }
  };
  while (!quit_) {
    if (folder_changed_) {
      folder_changed_ = false;
      const std::filesystem::path folder = folder_;
      const uint64_t generation = folder_generation_;
      tracks_.clear();
      order_.clear();
      markers_.clear();
      read_ = write_ = fading_until_ = 0;
      play_pos_ = decode_pos_ = 0;
      dealt_ahead_ = -1;
      list_ended_ = false;
      request_ = Request::kNone;
      failures_ = 0;
      folder_covers_.clear();
      state_ = PlayState::kEmpty;
      has_songs_ = false;
      scanning_ = true;
      ++songs_generation_;
      close_decoder();
      lock.unlock();
      if (scanner.joinable()) scanner.join();  // an older scan stops at its next file (its generation is old)
      scanner = std::thread([this, folder, generation] { Scan(folder, generation); });
      lock.lock();
      continue;
    }

    if (request_ != Request::kNone) {
      const Request request = request_;
      request_ = Request::kNone;
      list_ended_ = false;
      if (request == Request::kReorder) {
        // SHUFFLE or REPEAT changed: the playing song stays, anything decoded after it goes and is decided again.
        // REPEAT OFF takes back a round dealt ahead of the playhead (the list ends with the round that plays).
        if (repeat_ == Repeat::kOff && dealt_ahead_ > play_pos_ && size_t(dealt_ahead_) < order_.size()) {
          order_.resize(size_t(dealt_ahead_));
        }
        if (markers_.size() > 1) {
          write_ = markers_[1].at;
          markers_.resize(1);
          close_decoder();
          markers_.front().order_pos = play_pos_;
          after_end(play_pos_);
        } else if (!markers_.empty()) {
          markers_.front().order_pos = play_pos_;
          if (decoder_) {
            decode_pos_ = play_pos_;
          } else {
            after_end(play_pos_);
          }
        } else {
          decode_pos_ = play_pos_;
        }
      } else {
        // A jump or a restart: the ring goes (faded out when heard); the song at play_pos_ opens from its start.
        Flush(state_ == PlayState::kPlaying || gain_now_ > 0.0f);
        close_decoder();
        decode_pos_ = play_pos_;
      }
      continue;
    }

    if (tracks_.empty() || failures_ >= int(tracks_.size())) {
      wake_.wait_for(lock, std::chrono::milliseconds(50));
      continue;
    }

    // The playing song's cover, when the song changed.
    if (!markers_.empty() && markers_.front().track != cover_track_) {
      const int track = markers_.front().track;
      lock.unlock();
      LoadCover(track);
      lock.lock();
      continue;
    }

    if (list_ended_) {
      // REPEAT OFF, the last song all decoded: nothing more until a command (or the end, Mix's EndOfList).
      wake_.wait_for(lock, std::chrono::milliseconds(50));
      continue;
    }

    if (!decoder_) {
      if (kRingFrames - (write_ - read_) < kFadeFrames) {
        wake_.wait_for(lock, std::chrono::milliseconds(20));
        continue;
      }
      lock.unlock();
      OpenTrack();
      lock.lock();
      continue;
    }

    // Frames the resampler holds, else the song's next chunk through it.
    lock.unlock();
    size_t ready = resampler_.Available();
    if (ready == 0 && !source_ended_) {
      const uint32_t channels = decoder_->channels();
      source.resize(kChunkFrames * channels);
      const uint64_t got = decoder_->Read(source.data(), kChunkFrames);
      const uint32_t l = decoder_->left(), r = decoder_->right();
      for (uint64_t i = 0; i < got; ++i) {
        stereo[i * 2] = source[i * channels + l];
        stereo[i * 2 + 1] = source[i * channels + r];
      }
      if (got) resampler_.Push(stereo.data(), size_t(got));
      if (got < kChunkFrames) {
        resampler_.Finish();
        source_ended_ = true;
      }
      ready = resampler_.Available();
    }
    lock.lock();
    if (request_ != Request::kNone || folder_changed_ || quit_) continue;

    if (ready) {
      const uint64_t room = kRingFrames - (write_ - read_);
      if (room == 0) {
        wake_.wait_for(lock, std::chrono::milliseconds(20));
        continue;
      }
      // The filter runs without the mutex (the audio thread waits on it); the room only grows meanwhile.
      const size_t n = size_t(std::min<uint64_t>({ready, room, uint64_t(kChunkFrames * 2)}));
      out.resize(n * 2);
      lock.unlock();
      resampler_.Pull(out.data(), n);
      lock.lock();
      // A jump or restart came meanwhile: these frames go. (A reorder keeps them: they are the song's own.)
      if (request_ == Request::kJump || request_ == Request::kRestart || folder_changed_ || quit_) continue;
      if (request_ == Request::kReorder && markers_.size() > 1 && markers_.back().track == decoder_track_) {
        continue;  // they are the next song's, which the reorder drops
      }
      for (size_t i = 0; i < n; ++i) {
        const size_t at = size_t((write_ + i) % kRingFrames) * 2;
        ring_[at] = out[i * 2];
        ring_[at + 1] = out[i * 2 + 1];
      }
      write_ += n;
      changed_.notify_all();
      if (kRingFrames - (write_ - read_) < kChunkFrames * 2) wake_.wait_for(lock, std::chrono::milliseconds(20));
      continue;
    }

    if (source_ended_) {
      // The song is all in the ring: the next one (by REPEAT) opens straight after it (no gap).
      close_decoder();
      if (request_ == Request::kNone && !folder_changed_ && !quit_) after_end(decode_pos_);
      changed_.notify_all();
    }
  }
  close_decoder();
  lock.unlock();
  if (scanner.joinable()) scanner.join();
}
void Player::LoadCover(int track) {
  std::filesystem::path path;
  {
    std::lock_guard lock(mutex_);
    if (track < 0 || track >= int(tracks_.size())) return;
    path = tracks_[size_t(track)].path;
  }
  // The song's own picture first; else its folder's (cover.jpg and the like), decoded once per folder.
  Tags tags = ReadTags(path, true);
  std::vector<uint8_t> rgba;
  uint32_t width = 0, height = 0;
  if (!tags.picture.empty()) DecodePicture(tags.picture, kCoverSide, &rgba, &width, &height);
  if (rgba.empty()) {
    const std::filesystem::path folder = path.parent_path();
    auto it = folder_covers_.find(folder);
    if (it == folder_covers_.end()) {
      if (folder_covers_.size() >= 32) folder_covers_.clear();
      FolderCover cover;
      const std::vector<uint8_t> encoded = FolderPicture(path);
      if (!encoded.empty()) DecodePicture(encoded, kCoverSide, &cover.rgba, &cover.width, &cover.height);
      it = folder_covers_.emplace(folder, std::move(cover)).first;
    }
    rgba = it->second.rgba;
    width = it->second.width;
    height = it->second.height;
  }
  std::lock_guard lock(mutex_);
  cover_track_ = track;
  cover_ = std::move(rgba);
  cover_width_ = width;
  cover_height_ = height;
  ++cover_generation_;
}

// The folder's songs: their files first (the list can play at once, named by file), then their tags and lengths,
// read in parallel and published as they come in.
void Player::Scan(std::filesystem::path folder, uint64_t generation) {
  auto current = [&] {
    std::lock_guard lock(mutex_);
    return generation == folder_generation_ && !quit_;
  };
  std::vector<std::filesystem::path> files;
  std::error_code error;
  if (!folder.empty()) {
    std::filesystem::recursive_directory_iterator it(
        folder, std::filesystem::directory_options::skip_permission_denied, error);
    for (; !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
      std::error_code type_error;
      if (it->is_regular_file(type_error) && FormatOf(it->path()) != Format::kUnknown) files.push_back(it->path());
      if (files.size() % 256 == 0 && !current()) return;
    }
  }
  std::vector<std::pair<std::wstring, std::filesystem::path>> keyed;
  keyed.reserve(files.size());
  for (auto& f : files) keyed.emplace_back(SortKey(f.lexically_relative(folder)), std::move(f));
  std::sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

  std::vector<Track> tracks(keyed.size());
  for (size_t i = 0; i < keyed.size(); ++i) {
    tracks[i].path = std::move(keyed[i].second);
    tracks[i].title = TitleFromFileName(tracks[i].path);
  }
  {
    std::lock_guard lock(mutex_);
    if (generation != folder_generation_ || quit_) return;
    tracks_ = tracks;
    ++songs_generation_;
    BuildOrder(-1);
    decode_pos_ = play_pos_;
    state_ = tracks_.empty() ? PlayState::kEmpty : want_play_ ? PlayState::kPlaying : PlayState::kStopped;
    has_songs_ = !tracks_.empty();
  }
  wake_.notify_all();
  changed_.notify_all();

  // Tags and lengths, on the cores.
  std::atomic<size_t> next{0};
  std::atomic<bool> stop{false};
  const size_t workers = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 8);
  std::vector<std::thread> pool;
  for (size_t w = 0; w < std::min(workers, tracks.size()); ++w) {
    pool.emplace_back([&] {
      for (size_t i = next++; i < tracks.size() && !stop; i = next++) {
        Tags tags = ReadTags(tracks[i].path, false);
        if (!tags.title.empty()) tracks[i].title = std::move(tags.title);
        tracks[i].artist = std::move(tags.artist);
        uint64_t frames = 0;
        uint32_t rate = 0;
        if (ReadLength(tracks[i].path, &frames, &rate) && rate) {
          tracks[i].length_ms = uint32_t(std::min<uint64_t>(frames * 1000 / rate, UINT32_MAX));
        } else {
          tracks[i].bad = true;
        }
      }
    });
  }
  // Watches for a newer folder meanwhile.
  while (next < tracks.size()) {
    if (!current()) {
      stop = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  for (auto& t : pool) t.join();
  std::lock_guard lock(mutex_);
  if (stop || generation != folder_generation_ || quit_ || tracks_.size() != tracks.size()) return;
  for (size_t i = 0; i < tracks.size(); ++i) {
    tracks_[i].title = std::move(tracks[i].title);
    tracks_[i].artist = std::move(tracks[i].artist);
    tracks_[i].length_ms = tracks[i].length_ms;
    tracks_[i].bad = tracks_[i].bad || tracks[i].bad;
  }
  ++songs_generation_;
  scanning_ = false;
  changed_.notify_all();
}

// ---------------------------------------------------------------------------------------------------------------
// The audio thread.

void Player::Mix(float* left, float* right, size_t count, float gain, bool audible) {
  std::lock_guard lock(mutex_);
  const float target = state_ == PlayState::kPlaying && audible ? gain : 0.0f;
  if (gain_now_ <= 0.0f && target <= 0.0f) {
    // Nothing heard: a cut song's faded tail is dropped, the place is held.
    if (read_ < fading_until_) {
      read_ = std::min(write_, fading_until_);
      PopMarkers();
    }
    cut_pending_ = false;
    return;
  }
  const size_t n = size_t(std::min<uint64_t>(write_ - read_, count));
  float g = gain_now_;
  size_t i = 0;
  for (; i < n; ++i) {
    const uint64_t at_frame = read_ + i;
    if (at_frame >= fading_until_) {
      // Past a cut's own fade-out: the level drops at once when the music is no longer wanted there.
      if (cut_pending_) {
        cut_pending_ = false;
        if (target <= 0.0f) g = 0.0f;
      }
      g = g < target ? std::min(target, g + kRampPerSample) : std::max(target, g - kRampPerSample);
      if (g <= 0.0f && target <= 0.0f) break;  // faded out: the place is held here
    }
    const size_t at = size_t(at_frame % kRingFrames) * 2;
    left[i] += ring_[at] * g;
    right[i] += ring_[at + 1] * g;
  }
  gain_now_ = g;
  read_ += i;
  PopMarkers();
  // REPEAT OFF: the list's last song heard to its end.
  if (list_ended_ && read_ >= write_ && state_ == PlayState::kPlaying && request_ == Request::kNone) EndOfList();
  if (i) wake_.notify_one();
}

void Player::PopMarkers() {
  while (markers_.size() > 1 && markers_[1].at <= read_) {
    markers_.pop_front();
    play_pos_ = markers_.front().order_pos;
    if (play_pos_ >= dealt_ahead_) dealt_ahead_ = -1;
  }
}
// ---------------------------------------------------------------------------------------------------------------
// Status (any thread).

PlayerStatus Player::Status() const {
  std::lock_guard lock(mutex_);
  PlayerStatus s;
  s.state = state_;
  s.scanning = scanning_;
  s.shuffle = shuffle_;
  s.repeat = repeat_;
  s.song_count = uint32_t(tracks_.size());
  s.songs_generation = songs_generation_;
  s.cover_generation = cover_generation_;
  s.gain = gain_now_;
  s.buffered = write_ - read_;
  if (state_ == PlayState::kStopped && !tracks_.empty()) {
    // STOP: the song at its start from the moment it is pressed (the ring may still hold the cut's 10 ms fade-out,
    // with the old place's marker).
    s.index = const_cast<Player*>(this)->TrackAt(play_pos_);
  } else if (!markers_.empty()) {
    const Marker& m = markers_.front();
    s.index = m.track;
    const uint64_t frames = m.first_frame + (read_ > m.at ? read_ - m.at : 0);
    s.position_ms = uint32_t(std::min<uint64_t>(frames * 1000 / kOutputRate, UINT32_MAX));
  } else if (!tracks_.empty()) {
    s.index = const_cast<Player*>(this)->TrackAt(play_pos_);
  }
  return s;
}

Track Player::Current() const {
  std::lock_guard lock(mutex_);
  int track = -1;
  if (!markers_.empty()) {
    track = markers_.front().track;
  } else if (!tracks_.empty()) {
    track = const_cast<Player*>(this)->TrackAt(play_pos_);
  }
  return track >= 0 && track < int(tracks_.size()) ? tracks_[size_t(track)] : Track{};
}

std::vector<Track> Player::Songs(uint32_t* generation) const {
  std::lock_guard lock(mutex_);
  if (generation) *generation = songs_generation_;
  return tracks_;
}

bool Player::Cover(std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height, uint32_t* generation) const {
  std::lock_guard lock(mutex_);
  if (generation) *generation = cover_generation_;
  const int playing = markers_.empty() ? -1 : markers_.front().track;
  const bool have = !cover_.empty() && cover_track_ == playing;
  if (rgba) {
    if (have) {
      *rgba = cover_;
    } else {
      rgba->clear();
    }
  }
  if (width) *width = have ? cover_width_ : 0;
  if (height) *height = have ? cover_height_ : 0;
  return have;
}

bool Player::WaitScanned(int ms) const {
  std::unique_lock lock(mutex_);
  return changed_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return !scanning_ && !folder_changed_; });
}

bool Player::WaitBuffered(size_t frames, int ms) const {
  std::unique_lock lock(mutex_);
  return changed_.wait_for(lock, std::chrono::milliseconds(ms),
                           [&] { return write_ - read_ >= frames || list_ended_; });
}

}  // namespace fm4::music
