// The custom-music decoders (app\music_codecs.h). The libraries' implementations are compiled here, once:
// dr_mp3 0.7.4, dr_flac 0.13.4, dr_wav 0.14.6 (mackron/dr_libs, public domain or MIT-0) and stb_vorbis 1.25
// (nothings/stb, public domain or MIT), unmodified, in fm4\thirdparty.
#include "app/music_codecs.h"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <string>

#define DR_MP3_IMPLEMENTATION
#define DR_FLAC_IMPLEMENTATION
#define DR_WAV_IMPLEMENTATION
#include "dr_flac.h"
#include "dr_mp3.h"
#include "dr_wav.h"

#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"

namespace fm4::music {
namespace {

std::FILE* OpenFile(const std::filesystem::path& path) {
#if defined(_WIN32)
  return _wfopen(path.c_str(), L"rb");
#else
  return std::fopen(path.c_str(), "rb");
#endif
}

class Mp3 final : public Decoder {
 public:
  bool Open(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (!drmp3_init_file_w(&mp3_, path.c_str(), nullptr)) return false;
#else
    if (!drmp3_init_file(&mp3_, path.c_str(), nullptr)) return false;
#endif
    open_ = true;
    channels_ = mp3_.channels;
    rate_ = mp3_.sampleRate;
    left_ = 0;
    right_ = channels_ > 1 ? 1 : 0;
    if (mp3_.totalPCMFrameCount != DRMP3_UINT64_MAX) frames_ = drmp3_get_pcm_frame_count(&mp3_);
    return channels_ > 0 && rate_ > 0;
  }
  ~Mp3() override {
    if (open_) drmp3_uninit(&mp3_);
  }
  uint64_t Read(float* out, uint64_t count) override { return drmp3_read_pcm_frames_f32(&mp3_, count, out); }
  bool Seek(uint64_t frame) override { return drmp3_seek_to_pcm_frame(&mp3_, frame) != 0; }
  // The length by a scan of every frame header (no decoding), for a file without a Xing / Info / VBRI header.
  uint64_t ScanLength() { return frames_ ? frames_ : drmp3_get_pcm_frame_count(&mp3_); }

 private:
  drmp3 mp3_{};
  bool open_ = false;
};

class Flac final : public Decoder {
 public:
  bool Open(const std::filesystem::path& path) {
#if defined(_WIN32)
    flac_ = drflac_open_file_w(path.c_str(), nullptr);
#else
    flac_ = drflac_open_file(path.c_str(), nullptr);
#endif
    if (!flac_) return false;
    channels_ = flac_->channels;
    rate_ = flac_->sampleRate;
    left_ = 0;
    right_ = channels_ > 1 ? 1 : 0;
    frames_ = flac_->totalPCMFrameCount;
    return channels_ > 0 && rate_ > 0;
  }
  ~Flac() override {
    if (flac_) drflac_close(flac_);
  }
  uint64_t Read(float* out, uint64_t count) override { return drflac_read_pcm_frames_f32(flac_, count, out); }
  bool Seek(uint64_t frame) override { return drflac_seek_to_pcm_frame(flac_, frame) != 0; }

 private:
  drflac* flac_ = nullptr;
};

class Wav final : public Decoder {
 public:
  bool Open(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (!drwav_init_file_w(&wav_, path.c_str(), nullptr)) return false;
#else
    if (!drwav_init_file(&wav_, path.c_str(), nullptr)) return false;
#endif
    open_ = true;
    channels_ = wav_.channels;
    rate_ = wav_.sampleRate;
    left_ = 0;
    right_ = channels_ > 1 ? 1 : 0;
    frames_ = wav_.totalPCMFrameCount;
    return channels_ > 0 && rate_ > 0;
  }
  ~Wav() override {
    if (open_) drwav_uninit(&wav_);
  }
  uint64_t Read(float* out, uint64_t count) override { return drwav_read_pcm_frames_f32(&wav_, count, out); }
  bool Seek(uint64_t frame) override { return drwav_seek_to_pcm_frame(&wav_, frame) != 0; }

 private:
  drwav wav_{};
  bool open_ = false;
};

class Vorbis final : public Decoder {
 public:
  bool Open(const std::filesystem::path& path) {
    std::FILE* file = OpenFile(path);
    if (!file) return false;
    int error = 0;
    vorbis_ = stb_vorbis_open_file(file, 1, &error, nullptr);  // closes the file with the decoder, or on failure
    if (!vorbis_) return false;
    const stb_vorbis_info info = stb_vorbis_get_info(vorbis_);
    channels_ = uint32_t(std::max(info.channels, 0));
    rate_ = info.sample_rate;
    // Vorbis channel order: 3 channels and more put the centre second (L C R ...); 4 channels are FL FR RL RR.
    left_ = 0;
    right_ = channels_ == 1 ? 0 : (channels_ == 2 || channels_ == 4) ? 1 : 2;
    frames_ = stb_vorbis_stream_length_in_samples(vorbis_);
    return channels_ > 0 && rate_ > 0;
  }
  ~Vorbis() override {
    if (vorbis_) stb_vorbis_close(vorbis_);
  }
  uint64_t Read(float* out, uint64_t count) override {
    uint64_t done = 0;
    while (done < count) {
      const int want = int(std::min<uint64_t>(count - done, 4096));
      const int got = stb_vorbis_get_samples_float_interleaved(vorbis_, int(channels_), out + done * channels_,
                                                               want * int(channels_));
      if (got <= 0) break;
      done += uint64_t(got);
    }
    return done;
  }
  bool Seek(uint64_t frame) override {
    return frame == 0 ? stb_vorbis_seek_start(vorbis_) != 0 : stb_vorbis_seek(vorbis_, unsigned(frame)) != 0;
  }

 private:
  stb_vorbis* vorbis_ = nullptr;
};

template <typename T>
std::unique_ptr<Decoder> Try(const std::filesystem::path& path) {
  auto decoder = std::make_unique<T>();
  if (!decoder->Open(path)) return nullptr;
  return decoder;
}

}  // namespace

Format FormatOf(const std::filesystem::path& path) {
  std::wstring ext = path.extension().wstring();
  for (wchar_t& c : ext) c = wchar_t(std::towlower(c));
  if (ext == L".mp3") return Format::kMp3;
  if (ext == L".flac") return Format::kFlac;
  if (ext == L".ogg" || ext == L".oga") return Format::kOgg;
  if (ext == L".wav") return Format::kWav;
  return Format::kUnknown;
}

std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& path) {
  switch (FormatOf(path)) {
    case Format::kMp3:
      return Try<Mp3>(path);
    case Format::kFlac:
      return Try<Flac>(path);
    case Format::kOgg:
      return Try<Vorbis>(path);
    case Format::kWav:
      return Try<Wav>(path);
    default:
      return nullptr;
  }
}

bool ReadLength(const std::filesystem::path& path, uint64_t* frames, uint32_t* rate) {
  *frames = 0;
  *rate = 0;
  if (FormatOf(path) == Format::kMp3) {
    Mp3 mp3;
    if (!mp3.Open(path)) return false;
    *frames = mp3.ScanLength();
    *rate = mp3.rate();
    return true;
  }
  std::unique_ptr<Decoder> decoder = OpenDecoder(path);
  if (!decoder) return false;
  *frames = decoder->frames();
  *rate = decoder->rate();
  return true;
}

}  // namespace fm4::music
