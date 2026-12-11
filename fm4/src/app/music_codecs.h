// The custom-music player's decoders: MP3 (dr_mp3), FLAC (dr_flac),
// WAV (dr_wav) and Ogg Vorbis (stb_vorbis), all from fm4\thirdparty, each read as float frames at the file's own
// rate. The player's thread only (a decoder is not shared between threads).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace fm4::music {

enum class Format : uint8_t { kUnknown, kMp3, kFlac, kOgg, kWav };

// By the file name's extension (.mp3, .flac, .ogg / .oga, .wav; any case).
Format FormatOf(const std::filesystem::path& path);

class Decoder {
 public:
  virtual ~Decoder() = default;
  uint32_t channels() const { return channels_; }
  uint32_t rate() const { return rate_; }
  // The song's length in frames, 0 when not known.
  uint64_t frames() const { return frames_; }
  // The channels taken as left and right for stereo (Vorbis puts the centre second from three channels up).
  uint32_t left() const { return left_; }
  uint32_t right() const { return right_; }

  // Up to `count` frames, interleaved (channels() floats a frame), into `out`. The frames read: fewer only at the
  // end of the song or on a damaged file, 0 then.
  virtual uint64_t Read(float* out, uint64_t count) = 0;
  // Back to frame `frame` (0 = the start).
  virtual bool Seek(uint64_t frame) = 0;

 protected:
  uint32_t channels_ = 0, rate_ = 0, left_ = 0, right_ = 0;
  uint64_t frames_ = 0;
};

// The decoder for the file, null when it cannot be opened or holds no audio this player plays.
std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& path);

// The song's length in frames and its rate, without decoding where the format says it (FLAC, WAV, Ogg, an MP3 with a
// Xing / Info / VBRI header); an MP3 without one is scanned frame header by frame header. False when the file
// cannot be opened.
bool ReadLength(const std::filesystem::path& path, uint64_t* frames, uint32_t* rate);

}  // namespace fm4::music
