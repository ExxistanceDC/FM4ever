// The custom-music the unit test: tags (ID3v2.2 / 2.3 / 2.4, ID3v1, Vorbis comment, FLAC, Ogg,
// WAV), the resampler, and the player on made-up WAV songs in a scratch folder: the folder's order, songs back to
// back without a gap, NEXT / PREVIOUS / STOP / PAUSE / a chosen song, the shuffled order kept for PREVIOUS, and REPEAT
// (OFF / TRACK / PLAYLIST, changed mid-song).
// Built only when asked for: cmake --build out\fm4 --target fm4_custom_music_test, then
// out\fm4\fm4_custom_music_test.exe [scratch folder] (default: the system's temp folder); --decode <file>... describes
// real files instead.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app/music_codecs.h"
#include "app/music_player.h"
#include "app/music_resample.h"
#include "app/music_tags.h"

namespace {

using namespace fm4::music;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL: %s\n", what);
  }
}

// --- Byte builders -------------------------------------------------------------------------------------------

using Bytes = std::vector<uint8_t>;

void Put(Bytes* b, const void* p, size_t n) {
  b->insert(b->end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
}
void PutStr(Bytes* b, const char* s) { Put(b, s, std::strlen(s)); }
void Be32(Bytes* b, uint32_t v) {
  const uint8_t x[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
  Put(b, x, 4);
}
void Le32(Bytes* b, uint32_t v) {
  const uint8_t x[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
  Put(b, x, 4);
}
void Le16(Bytes* b, uint16_t v) {
  const uint8_t x[2] = {uint8_t(v), uint8_t(v >> 8)};
  Put(b, x, 2);
}
void SyncSafe(Bytes* b, uint32_t v) {
  const uint8_t x[4] = {uint8_t(v >> 21 & 0x7F), uint8_t(v >> 14 & 0x7F), uint8_t(v >> 7 & 0x7F), uint8_t(v & 0x7F)};
  Put(b, x, 4);
}

Bytes Id3Tag(int major, const std::vector<std::pair<std::string, Bytes>>& frames, uint8_t flags = 0) {
  Bytes body;
  for (const auto& [id, data] : frames) {
    PutStr(&body, id.c_str());
    if (major == 2) {
      const uint8_t s[3] = {uint8_t(data.size() >> 16), uint8_t(data.size() >> 8), uint8_t(data.size())};
      Put(&body, s, 3);
    } else {
      if (major == 4) {
        SyncSafe(&body, uint32_t(data.size()));
      } else {
        Be32(&body, uint32_t(data.size()));
      }
      body.push_back(0);
      body.push_back(0);
    }
    Put(&body, data.data(), data.size());
  }
  body.resize(body.size() + 16, 0);  // padding
  Bytes tag;
  PutStr(&tag, "ID3");
  tag.push_back(uint8_t(major));
  tag.push_back(0);
  tag.push_back(flags);
  SyncSafe(&tag, uint32_t(body.size()));
  Put(&tag, body.data(), body.size());
  return tag;
}

Bytes Text(uint8_t encoding, const Bytes& text) {
  Bytes b{encoding};
  Put(&b, text.data(), text.size());
  return b;
}
Bytes Ascii(const char* s) { return Bytes(s, s + std::strlen(s)); }
Bytes Utf16Bom(const char16_t* s) {
  Bytes b{0xFF, 0xFE};
  for (; *s; ++s) Le16(&b, uint16_t(*s));
  return b;
}

Bytes FlacPictureBlock(uint32_t type, const Bytes& image) {
  Bytes b;
  Be32(&b, type);
  Be32(&b, 10);
  PutStr(&b, "image/jpeg");
  Be32(&b, 0);
  for (int i = 0; i < 4; ++i) Be32(&b, 0);
  Be32(&b, uint32_t(image.size()));
  Put(&b, image.data(), image.size());
  return b;
}

std::string Base64(const Bytes& data) {
  static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < data.size(); i += 3) {
    const uint32_t v = uint32_t(data[i]) << 16 | (i + 1 < data.size() ? uint32_t(data[i + 1]) << 8 : 0) |
                       (i + 2 < data.size() ? data[i + 2] : 0);
    out += k[v >> 18 & 63];
    out += k[v >> 12 & 63];
    out += i + 1 < data.size() ? k[v >> 6 & 63] : '=';
    out += i + 2 < data.size() ? k[v & 63] : '=';
  }
  return out;
}

Bytes VorbisComment(const std::vector<std::string>& comments) {
  Bytes b;
  Le32(&b, 6);
  PutStr(&b, "vendor");
  Le32(&b, uint32_t(comments.size()));
  for (const std::string& c : comments) {
    Le32(&b, uint32_t(c.size()));
    PutStr(&b, c.c_str());
  }
  return b;
}

// An Ogg page of the stream `serial` holding `segments` (lacing values) and `body`.
void OggPage(Bytes* out, uint32_t serial, uint32_t sequence, const std::vector<uint8_t>& lacing, const Bytes& body) {
  PutStr(out, "OggS");
  out->push_back(0);
  out->push_back(0);
  for (int i = 0; i < 8; ++i) out->push_back(0);
  Le32(out, serial);
  Le32(out, sequence);
  Le32(out, 0);  // CRC (not checked by the tag reader)
  out->push_back(uint8_t(lacing.size()));
  Put(out, lacing.data(), lacing.size());
  Put(out, body.data(), body.size());
}

// --- Tags ----------------------------------------------------------------------------------------------------

void TestTags() {
  const Bytes jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4};
  const Bytes png = {0x89, 'P', 'N', 'G', 9, 9};

  {  // ID3v2.3: UTF-16 title, Latin-1 artist, a back cover then the front cover
    Bytes back{0};
    PutStr(&back, "image/png");
    back.push_back(0);
    back.push_back(4);  // back cover
    back.push_back(0);  // empty description
    Put(&back, png.data(), png.size());
    Bytes front{1};
    PutStr(&front, "image/jpeg");
    front.push_back(0);
    front.push_back(3);  // front cover
    Put(&front, Utf16Bom(u"d").data(), 4);
    front.push_back(0);
    front.push_back(0);
    Put(&front, jpeg.data(), jpeg.size());
    const Bytes tag = Id3Tag(3, {{"TIT2", Text(1, Utf16Bom(u"Café ♫"))},
                                 {"TPE1", Text(0, Bytes{'B', 0xE9, 'a'})},
                                 {"APIC", back},
                                 {"APIC", front}});
    Tags t;
    ParseId3v2(tag.data(), tag.size(), true, &t);
    Check(t.title == "Caf\xC3\xA9 \xE2\x99\xAB", "ID3v2.3 UTF-16 title");
    Check(t.artist == "B\xC3\xA9" "a", "ID3v2.3 Latin-1 artist");
    Check(t.picture == jpeg && t.picture_type == 3, "ID3v2.3 front cover preferred");
    Tags no_picture;
    ParseId3v2(tag.data(), tag.size(), false, &no_picture);
    Check(no_picture.picture.empty() && no_picture.title == t.title, "ID3v2.3 without the picture");
  }
  {  // ID3v2.4: UTF-8, sync-safe sizes, multiple values, TPE2 only as the artist
    const Bytes tag = Id3Tag(4, {{"TPE2", Text(3, Ascii("Band"))}, {"TIT2", Text(3, Ascii("One\0Two"))}});
    Bytes title = Text(3, Ascii("One"));
    title.push_back(0);
    PutStr(&title, "Two");
    const Bytes tag2 = Id3Tag(4, {{"TPE2", Text(3, Ascii("Band"))}, {"TIT2", title}});
    Tags t;
    ParseId3v2(tag2.data(), tag2.size(), true, &t);
    Check(t.title == "One", "ID3v2.4 first of several values");
    Check(t.artist == "Band", "ID3v2.4 album artist when there is no artist");
    Tags t2;
    const Bytes tag3 = Id3Tag(4, {{"TPE2", Text(3, Ascii("Band"))}, {"TPE1", Text(3, Ascii("Vocalist"))}});
    ParseId3v2(tag3.data(), tag3.size(), false, &t2);
    Check(t2.artist == "Vocalist", "ID3v2.4 artist over album artist");
    (void)tag;
  }
  {  // ID3v2.3 with the whole tag unsynchronised: an 0xFF in the text gets a 0x00 after it
    Bytes raw = Id3Tag(3, {{"TIT2", Text(0, Bytes{'A', 0xFF, 'B'})}}, 0x80);
    Bytes unsynced(raw.begin(), raw.begin() + 10);
    for (size_t i = 10; i < raw.size(); ++i) {
      unsynced.push_back(raw[i]);
      if (raw[i] == 0xFF) unsynced.push_back(0x00);
    }
    // The size in the header counts the unsynchronised body.
    const uint32_t body = uint32_t(unsynced.size() - 10);
    unsynced[6] = uint8_t(body >> 21 & 0x7F);
    unsynced[7] = uint8_t(body >> 14 & 0x7F);
    unsynced[8] = uint8_t(body >> 7 & 0x7F);
    unsynced[9] = uint8_t(body & 0x7F);
    Tags t;
    ParseId3v2(unsynced.data(), unsynced.size(), false, &t);
    Check(t.title == "A\xC3\xBF" "B", "ID3v2.3 unsynchronised tag");
  }
  {  // ID3v2.2
    Bytes pic{0};
    PutStr(&pic, "JPG");
    pic.push_back(3);
    pic.push_back(0);
    Put(&pic, jpeg.data(), jpeg.size());
    const Bytes tag = Id3Tag(2, {{"TT2", Text(0, Ascii("Old"))}, {"TP1", Text(0, Ascii("Timer"))}, {"PIC", pic}});
    Tags t;
    ParseId3v2(tag.data(), tag.size(), true, &t);
    Check(t.title == "Old" && t.artist == "Timer" && t.picture == jpeg, "ID3v2.2");
  }
  {  // An MP3 file: ID3v2 with a title only, ID3v1 fills the artist
    Bytes file = Id3Tag(3, {{"TIT2", Text(0, Ascii("Title2"))}});
    file.resize(file.size() + 400, 0x55);
    Bytes v1(128, 0);
    std::memcpy(v1.data(), "TAG", 3);
    std::memcpy(v1.data() + 3, "Title1", 6);
    std::memcpy(v1.data() + 33, "Artist1   ", 10);
    Put(&file, v1.data(), v1.size());
    const Tags t = ParseFile(file.data(), file.size(), int(Format::kMp3), false);
    Check(t.title == "Title2" && t.artist == "Artist1", "MP3: ID3v2, then ID3v1 for what is missing");
  }
  {  // Vorbis comment: keys any case, METADATA_BLOCK_PICTURE
    const Bytes comment = VorbisComment({"title=Song", "ARTIST=Who", "ALBUMARTIST=Not",
                                         "METADATA_BLOCK_PICTURE=" + Base64(FlacPictureBlock(3, jpeg))});
    Tags t;
    ParseVorbisComment(comment.data(), comment.size(), true, &t);
    Check(t.title == "Song" && t.artist == "Who", "Vorbis comment");
    Check(t.picture == jpeg, "Vorbis comment METADATA_BLOCK_PICTURE");
  }
  {  // FLAC: STREAMINFO, VORBIS_COMMENT, PICTURE
    Bytes file;
    PutStr(&file, "fLaC");
    const Bytes info(34, 0);
    file.push_back(0);
    file.push_back(0);
    file.push_back(0);
    file.push_back(34);
    Put(&file, info.data(), info.size());
    const Bytes comment = VorbisComment({"TITLE=Flac Song", "ARTIST=Flac Artist"});
    file.push_back(4);
    file.push_back(uint8_t(comment.size() >> 16));
    file.push_back(uint8_t(comment.size() >> 8));
    file.push_back(uint8_t(comment.size()));
    Put(&file, comment.data(), comment.size());
    const Bytes picture = FlacPictureBlock(3, png);
    file.push_back(0x80 | 6);
    file.push_back(uint8_t(picture.size() >> 16));
    file.push_back(uint8_t(picture.size() >> 8));
    file.push_back(uint8_t(picture.size()));
    Put(&file, picture.data(), picture.size());
    const Tags t = ParseFile(file.data(), file.size(), int(Format::kFlac), true);
    Check(t.title == "Flac Song" && t.artist == "Flac Artist" && t.picture == png, "FLAC metadata blocks");
  }
  {  // Ogg: the comment packet split over two pages, after the identification packet
    Bytes ident{1};
    PutStr(&ident, "vorbis");
    ident.resize(30, 0);
    Bytes packet{3};
    PutStr(&packet, "vorbis");
    const Bytes comment = VorbisComment({"TITLE=" + std::string(300, 'x'), "ARTIST=Ogg"});
    Put(&packet, comment.data(), comment.size());
    packet.push_back(1);  // framing bit
    Bytes file;
    OggPage(&file, 7, 0, {uint8_t(ident.size())}, ident);
    // Page 2: 255 bytes of the comment packet (one full segment: the packet goes on).
    OggPage(&file, 7, 1, {255}, Bytes(packet.begin(), packet.begin() + 255));
    const size_t rest = packet.size() - 255;
    std::vector<uint8_t> lacing;
    for (size_t left = rest; ; left -= 255) {
      lacing.push_back(uint8_t(std::min<size_t>(left, 255)));
      if (left < 255) break;
    }
    OggPage(&file, 7, 2, lacing, Bytes(packet.begin() + 255, packet.end()));
    const Tags t = ParseFile(file.data(), file.size(), int(Format::kOgg), false);
    Check(t.title == std::string(300, 'x') && t.artist == "Ogg", "Ogg comment packet over two pages");
  }
  {  // WAV: LIST INFO
    Bytes list;
    PutStr(&list, "INFO");
    PutStr(&list, "INAM");
    Le32(&list, 5);
    PutStr(&list, "Wave");
    list.push_back(0);
    list.push_back(0);  // pad
    PutStr(&list, "IART");
    Le32(&list, 4);
    PutStr(&list, "Riff");
    Bytes file;
    PutStr(&file, "RIFF");
    Le32(&file, uint32_t(4 + 8 + list.size()));
    PutStr(&file, "WAVE");
    PutStr(&file, "LIST");
    Le32(&file, uint32_t(list.size()));
    Put(&file, list.data(), list.size());
    const Tags t = ParseFile(file.data(), file.size(), int(Format::kWav), false);
    Check(t.title == "Wave" && t.artist == "Riff", "WAV LIST INFO");
  }
  {  // Damaged: sizes past the end
    Bytes tag = Id3Tag(3, {{"TIT2", Text(0, Ascii("X"))}});
    tag[17] = 0x7F;  // the frame's size byte
    Tags t;
    ParseId3v2(tag.data(), tag.size(), true, &t);
    Check(t.title.empty(), "ID3v2 frame past the tag's end ignored");
    const Bytes junk(64, 0xFF);
    for (int f = 1; f <= 4; ++f) ParseFile(junk.data(), junk.size(), f, true);
    Check(true, "junk read without a crash");
  }
}

// --- Resampler -----------------------------------------------------------------------------------------------

void TestResampler() {
  {  // The same rate passes through untouched
    Resampler r;
    r.Reset(48000, 48000);
    std::vector<float> in(2000);
    for (size_t i = 0; i < in.size(); ++i) in[i] = float(i) * 0.001f;
    r.Push(in.data(), in.size() / 2);
    r.Finish();
    std::vector<float> out(in.size());
    const size_t n = r.Pull(out.data(), 1000);
    Check(n == 1000 && out == in, "48 kHz passes through");
  }
  {  // 44.1 kHz sine at 1 kHz -> 48 kHz: length, level and pitch
    Resampler r;
    r.Reset(44100, 48000);
    const size_t frames = 44100;
    std::vector<float> in(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
      in[i * 2] = in[i * 2 + 1] = float(0.5 * std::sin(2 * 3.14159265358979 * 1000.0 * double(i) / 44100.0));
    }
    std::vector<float> out;
    for (size_t at = 0; at < frames; at += 1000) {
      r.Push(in.data() + at * 2, std::min<size_t>(1000, frames - at));
      std::vector<float> chunk(r.Available() * 2);
      out.resize(out.size() + chunk.size());
      r.Pull(out.data() + out.size() - chunk.size(), chunk.size() / 2);
    }
    r.Finish();
    {
      std::vector<float> chunk(r.Available() * 2);
      const size_t n = r.Pull(chunk.data(), chunk.size() / 2);
      out.insert(out.end(), chunk.begin(), chunk.begin() + ptrdiff_t(n * 2));
    }
    const size_t got = out.size() / 2;
    Check(got >= 47995 && got <= 48020, "44.1 kHz -> 48 kHz: one second stays one second");
    double sum = 0;
    int crossings = 0;
    for (size_t i = 1000; i + 1000 < got; ++i) {
      sum += double(out[i * 2]) * out[i * 2];
      if ((out[i * 2] < 0) != (out[(i - 1) * 2] < 0)) ++crossings;
    }
    const double rms = std::sqrt(sum / double(got - 2000));
    Check(std::fabs(rms - 0.5 / std::sqrt(2.0)) < 0.002, "44.1 kHz -> 48 kHz: the level is kept");
    Check(std::abs(crossings - 2 * 1000 * int(got - 2000) / 48000) <= 2, "44.1 kHz -> 48 kHz: the pitch is kept");
    // A pure 1 kHz tone: nothing else in it (the error against an ideal sine at 48 kHz is small).
    double err = 0;
    for (size_t i = 1000; i + 1000 < got; ++i) {
      const double ideal = 0.5 * std::sin(2 * 3.14159265358979 * 1000.0 * double(i) / 48000.0);
      err = std::max(err, std::fabs(ideal - out[i * 2]));
    }
    Check(err < 2e-3, "44.1 kHz -> 48 kHz: close to the ideal sine");
  }
  {  // 96 kHz -> 48 kHz: a tone above 24 kHz is filtered away
    Resampler r;
    r.Reset(96000, 48000);
    const size_t frames = 96000;
    std::vector<float> in(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
      in[i * 2] = in[i * 2 + 1] = float(0.5 * std::sin(2 * 3.14159265358979 * 30000.0 * double(i) / 96000.0));
    }
    r.Push(in.data(), frames);
    r.Finish();
    std::vector<float> out(r.Available() * 2);
    const size_t n = r.Pull(out.data(), out.size() / 2);
    double peak = 0;
    for (size_t i = 100; i + 100 < n; ++i) peak = std::max(peak, double(std::fabs(out[i * 2])));
    Check(peak < 0.01, "96 kHz -> 48 kHz: 30 kHz is filtered out, not folded down");
  }
}

// --- The player on WAV files ---------------------------------------------------------------------------------

// A float WAV of `frames` frames whose every sample is `value` (mono or stereo), with LIST INFO tags.
void WriteWav(const std::filesystem::path& path, uint32_t rate, uint16_t channels, uint32_t frames, float value,
              const char* title, const Bytes* id3 = nullptr) {
  Bytes data;
  for (uint32_t i = 0; i < frames * channels; ++i) Put(&data, &value, 4);
  Bytes list;
  if (title) {
    PutStr(&list, "INFO");
    PutStr(&list, "INAM");
    const size_t n = std::strlen(title) + 1;
    Le32(&list, uint32_t(n));
    Put(&list, title, n);
    if (n & 1) list.push_back(0);
  }
  Bytes file;
  PutStr(&file, "RIFF");
  Le32(&file, uint32_t(4 + 8 + 16 + 8 + data.size() + (list.empty() ? 0 : 8 + list.size()) +
                      (id3 ? 8 + id3->size() + (id3->size() & 1) : 0)));
  PutStr(&file, "WAVE");
  PutStr(&file, "fmt ");
  Le32(&file, 16);
  Le16(&file, 3);  // IEEE float
  Le16(&file, channels);
  Le32(&file, rate);
  Le32(&file, rate * channels * 4);
  Le16(&file, uint16_t(channels * 4));
  Le16(&file, 32);
  if (!list.empty()) {
    PutStr(&file, "LIST");
    Le32(&file, uint32_t(list.size()));
    Put(&file, list.data(), list.size());
  }
  if (id3) {
    PutStr(&file, "id3 ");
    Le32(&file, uint32_t(id3->size()));
    Put(&file, id3->data(), id3->size());
    if (id3->size() & 1) file.push_back(0);
  }
  PutStr(&file, "data");
  Le32(&file, uint32_t(data.size()));
  Put(&file, data.data(), data.size());
  std::FILE* f = nullptr;
#if defined(_WIN32)
  f = _wfopen(path.c_str(), L"wb");
#else
  f = std::fopen(path.c_str(), "wb");
#endif
  if (f) {
    std::fwrite(file.data(), 1, file.size(), f);
    std::fclose(f);
  }
}

// Pulls `frames` frames out of the player as the audio thread does (256 at a time), waiting for the decoder.
std::vector<float> Listen(Player& player, size_t frames, bool audible = true) {
  std::vector<float> left;
  while (left.size() < frames) {
    player.WaitBuffered(256, 2000);
    float l[256] = {}, r[256] = {};
    player.Mix(l, r, 256, 1.0f, audible);
    left.insert(left.end(), l, l + 256);
  }
  left.resize(frames);
  return left;
}

// The value a song's samples hold: song i is 0.1 * (i + 1).
int SongOf(float sample) { return int(std::lround(sample * 10.0f)) - 1; }

void TestPlayer(const std::filesystem::path& scratch) {
  const std::filesystem::path folder = scratch / "fm4_custom_music_test";
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder / "Sub");
  // Folder order (case-insensitive): a.wav, B.wav, c.mp3 (not audio: skipped when opened), Sub/d.wav.
  WriteWav(folder / "a.wav", 48000, 2, 12000, 0.1f, "Alpha");
  WriteWav(folder / "B.wav", 48000, 1, 9000, 0.2f, nullptr);
  WriteWav(folder / "Sub" / "d.wav", 48000, 2, 6000, 0.4f, "Delta");
  {
    std::FILE* f = nullptr;
#if defined(_WIN32)
    f = _wfopen((folder / "c.mp3").c_str(), L"wb");
#else
    f = std::fopen((folder / "c.mp3").c_str(), "wb");
#endif
    if (f) {
      std::fputs("not an mp3", f);
      std::fclose(f);
    }
  }
  std::FILE* note = nullptr;
#if defined(_WIN32)
  note = _wfopen((folder / "readme.txt").c_str(), L"wb");
#else
  note = std::fopen((folder / "readme.txt").c_str(), "wb");
#endif
  if (note) std::fclose(note);

  Player player(12345);
  player.SetFolder(folder);
  Check(player.WaitScanned(5000), "the scan finishes");
  {
    uint32_t generation = 0;
    const std::vector<Track> songs = player.Songs(&generation);
    Check(songs.size() == 4, "four music files found (the text file left out)");
    if (songs.size() == 4) {
      Check(songs[0].title == "Alpha" && songs[1].title == "B" && songs[2].title == "c" && songs[3].title == "Delta",
            "folder order, tag titles, file names otherwise");
      Check(songs[0].length_ms == 250 && songs[1].length_ms == 187 && songs[3].length_ms == 125, "lengths");
      Check(songs[2].bad, "the damaged file is marked");
    }
  }
  Check(player.Status().state == PlayState::kStopped, "stopped until PLAY");

  // In order: a (12000), B (9000), [c skipped], d (6000), then a again: back to back, no gap.
  player.Play();
  const std::vector<float> run = Listen(player, 12000 + 9000 + 6000 + 3000);
  {
    // The first ~20 ms ramp in from silence; after that every sample is a song's own value.
    bool exact = true;
    for (size_t i = 960; i < run.size(); ++i) {
      const int expected = i < 12000 ? 0 : i < 21000 ? 1 : i < 27000 ? 3 : 0;
      if (SongOf(run[i]) != expected || std::fabs(run[i] - 0.1f * float(expected + 1)) > 1e-6f) {
        exact = false;
        std::printf("  sample %zu: %f\n", i, double(run[i]));
        break;
      }
    }
    Check(exact, "songs back to back without a gap, the damaged one skipped, then round again");
  }

  // NEXT goes to B; PREVIOUS back to a; positions restart.
  player.Next();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  {
    const std::vector<float> after = Listen(player, 2000);
    Check(SongOf(after[1500]) == 1, "NEXT: the following song");
  }
  player.Previous();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  {
    const std::vector<float> after = Listen(player, 2000);
    Check(SongOf(after[1500]) == 0, "PREVIOUS: the song before");
    Check(player.Status().index == 0, "PREVIOUS: status follows");
  }

  // PAUSE holds the place: nothing comes out, the position stays.
  Listen(player, 2048);
  player.Pause();
  Listen(player, 2048);  // ramps down
  const uint32_t paused_at = player.Status().position_ms;
  {
    const std::vector<float> silent = Listen(player, 4096);
    Check(std::all_of(silent.begin(), silent.end(), [](float s) { return s == 0.0f; }), "PAUSE: silence");
    Check(player.Status().position_ms == paused_at && player.Status().state == PlayState::kPaused,
          "PAUSE: the place is held");
  }
  player.Play();
  Listen(player, 1024);
  Check(player.Status().position_ms > paused_at, "PLAY after PAUSE: on from the place");

  // STOP: back to the song's start; PLAY starts it again. The position says so at once, before the cut's fade has
  // been heard.
  Listen(player, 4800);
  Check(player.Status().position_ms > 0, "STOP: the song had a place before");
  player.Stop();
  Check(player.Status().state == PlayState::kStopped && player.Status().position_ms == 0 && player.Status().index == 0,
        "STOP: at the start at once");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  Listen(player, 1024);
  Check(player.Status().state == PlayState::kStopped && player.Status().position_ms == 0, "STOP: at the start");
  player.Play();
  Listen(player, 960 * 2);
  Check(player.Status().index == 0 && player.Status().position_ms <= 45, "PLAY after STOP: the song from its start");

  // A chosen song.
  player.PlayIndex(3);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  {
    const std::vector<float> after = Listen(player, 2000);
    Check(SongOf(after[1500]) == 3 && player.Status().index == 3, "a chosen song plays");
  }

  // Not audible (a context the music does not own): nothing out, the place held.
  {
    Listen(player, 1000, false);  // ramps down
    const uint32_t at = player.Status().position_ms;
    const std::vector<float> silent = Listen(player, 2048, false);
    Check(std::all_of(silent.begin(), silent.end(), [](float s) { return s == 0.0f; }) &&
              player.Status().position_ms == at,
          "not audible: silent, the place held");
  }

  // SHUFFLE: an order of its own, and PREVIOUS walks back through it.
  player.SetShuffle(true);
  std::vector<int> forward;
  for (int i = 0; i < 6; ++i) {
    player.Next();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    Listen(player, 1500);
    forward.push_back(player.Status().index);
  }
  std::vector<int> backward;
  for (int i = 0; i < 5; ++i) {
    player.Previous();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    Listen(player, 1500);
    backward.push_back(player.Status().index);
  }
  bool walked_back = true;
  for (int i = 0; i < 5; ++i) walked_back = walked_back && backward[size_t(i)] == forward[size_t(4 - i)];
  if (!walked_back) {
    std::printf("  forward:");
    for (int i : forward) std::printf(" %d", i);
    std::printf("\n  backward:");
    for (int i : backward) std::printf(" %d", i);
    std::printf("\n");
  }
  Check(walked_back, "SHUFFLE: PREVIOUS goes back through the shuffled order");
  Check(std::none_of(forward.begin(), forward.end(), [](int i) { return i == 2; }),
        "SHUFFLE: the damaged song is never played");

  std::filesystem::remove_all(folder, error);
}

// --- A pause holds ---------------------------------------------------------------------------------------------

// The guide's PAUSE holds until PLAY: through the music's context changing (menus, races, replays), movies and
// loading screens (all of them the audio thread's `audible` going off and on), NEXT / PREVIOUS, a shuffle change and
// a new scan of the folder.
void TestPauseHolds(const std::filesystem::path& scratch) {
  const std::filesystem::path folder = scratch / "fm4_custom_music_pause";
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder, error);
  WriteWav(folder / "a.wav", 48000, 2, 96000, 0.1f, nullptr);
  WriteWav(folder / "b.wav", 48000, 2, 96000, 0.2f, nullptr);
  Player player(3);
  player.SetFolder(folder);
  player.WaitScanned(5000);
  player.Play();
  Listen(player, 4800);
  player.Pause();
  Listen(player, 2048);  // ramps down
  const uint32_t at = player.Status().position_ms;
  auto silent_and_held = [&](const char* what) {
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const std::vector<float> out = Listen(player, 2048);
    const bool silent = std::all_of(out.begin(), out.end(), [](float s) { return s == 0.0f; });
    Check(silent && player.Status().state == PlayState::kPaused, what);
  };
  for (int i = 0; i < 4; ++i) {
    Listen(player, 1024, i % 2 == 0);  // a race, a movie, a loading screen, the menus again
    Listen(player, 1024, true);
  }
  silent_and_held("pause: held through the context and movies coming and going");
  Check(player.Status().position_ms == at, "pause: the place is kept");
  player.Next();
  silent_and_held("pause: held through NEXT");
  player.Previous();
  silent_and_held("pause: held through PREVIOUS");
  player.SetShuffle(true);
  silent_and_held("pause: held through a shuffle change");
  player.SetFolder(folder);
  player.WaitScanned(5000);
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  {
    const std::vector<float> out = Listen(player, 2048);
    Check(std::all_of(out.begin(), out.end(), [](float s) { return s == 0.0f; }) &&
              player.Status().state != PlayState::kPlaying,
          "pause: a new scan of the folder doesn't start the music");
  }
  player.Play();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  Listen(player, 2048);
  Check(player.Status().state == PlayState::kPlaying, "pause: PLAY starts it again");
  std::filesystem::remove_all(folder, error);
}
// --- Covers ----------------------------------------------------------------------------------------------------

uint32_t Crc32(const uint8_t* p, size_t n, uint32_t crc = 0) {
  crc = ~crc;
  for (size_t i = 0; i < n; ++i) {
    crc ^= p[i];
    for (int k = 0; k < 8; ++k) crc = crc & 1 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
  }
  return ~crc;
}

// A w x h grey PNG (stored, not compressed).
Bytes Png(uint32_t w, uint32_t h) {
  Bytes raw;
  for (uint32_t y = 0; y < h; ++y) {
    raw.push_back(0);  // filter: none
    for (uint32_t x = 0; x < w * 4; ++x) raw.push_back(uint8_t(x % 4 == 3 ? 255 : 128));
  }
  Bytes z = {0x78, 0x01, 0x01, uint8_t(raw.size()), uint8_t(raw.size() >> 8), uint8_t(~raw.size()),
             uint8_t(~raw.size() >> 8)};
  Put(&z, raw.data(), raw.size());
  uint32_t a = 1, b = 0;
  for (uint8_t c : raw) {
    a = (a + c) % 65521;
    b = (b + a) % 65521;
  }
  Be32(&z, b << 16 | a);
  Bytes png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  auto chunk = [&](const char* type, const Bytes& body) {
    Be32(&png, uint32_t(body.size()));
    Bytes typed(type, type + 4);
    Put(&typed, body.data(), body.size());
    Put(&png, typed.data(), typed.size());
    Be32(&png, Crc32(typed.data(), typed.size()));
  };
  Bytes ihdr;
  Be32(&ihdr, w);
  Be32(&ihdr, h);
  for (uint8_t v : {8, 6, 0, 0, 0}) ihdr.push_back(v);  // 8-bit RGBA
  chunk("IHDR", ihdr);
  chunk("IDAT", z);
  chunk("IEND", {});
  return png;
}

void WriteBytes(const std::filesystem::path& path, const Bytes& data) {
  std::FILE* f = nullptr;
#if defined(_WIN32)
  f = _wfopen(path.c_str(), L"wb");
#else
  f = std::fopen(path.c_str(), "wb");
#endif
  if (f) {
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
  }
}

void TestCovers(const std::filesystem::path& scratch) {
  using P = std::filesystem::path;
  // The names' order, any case.
  Check(PickFolderPicture({P("song.mp3"), P("Folder.JPG"), P("cover.png"), P("notes.txt")}).filename() == "cover.png",
        "covers: cover before folder");
  Check(PickFolderPicture({P("AlbumArtSmall.jpg"), P("AlbumArt_{1A2B}_Large.jpg"), P("AlbumArt_{1A2B}_Small.jpg")})
                .filename() == "AlbumArt_{1A2B}_Large.jpg",
        "covers: Windows Media Player's large picture before its small ones");
  Check(PickFolderPicture({P("scan.png"), P("FRONT.JPEG"), P("Album.png")}).filename() == "FRONT.JPEG",
        "covers: front before album, any case, over another picture");
  Check(PickFolderPicture({P("scan.png"), P("song.flac")}).filename() == "scan.png", "covers: a folder's only picture");
  Check(PickFolderPicture({P("a.png"), P("b.jpg")}).empty() && PickFolderPicture({P("cover.gif")}).empty(),
        "covers: two other pictures, or no JPEG / PNG: none");
  Check(FolderPictureRank(P("COVER.PNG")) == 0 && FolderPictureRank(P("albumart.jpeg")) == 4 &&
            FolderPictureRank(P("cover.bmp")) == -1,
        "covers: ranks");

  // A song's own picture wins over its folder's; a song without one shows the folder's.
  const std::filesystem::path folder = scratch / "fm4_custom_music_covers";
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder / "Bare", error);
  Bytes apic{0};
  PutStr(&apic, "image/png");
  apic.push_back(0);
  apic.push_back(3);
  apic.push_back(0);
  const Bytes own = Png(8, 4);
  Put(&apic, own.data(), own.size());
  const Bytes id3 = Id3Tag(3, {{"TIT2", Text(0, Ascii("Own"))}, {"APIC", apic}});
  WriteWav(folder / "1 own.wav", 48000, 2, 48000, 0.1f, nullptr, &id3);
  WriteWav(folder / "2 plain.wav", 48000, 2, 48000, 0.2f, nullptr);
  WriteBytes(folder / "Cover.PNG", Png(6, 6));
  WriteWav(folder / "Bare" / "3 bare.wav", 48000, 2, 48000, 0.3f, nullptr);  // a folder with no picture
  Player player(7);
  player.SetFolder(folder);
  player.WaitScanned(5000);
  player.Play();
  // The cover of song `index` once it plays, waiting up to 2 s of wall time for the player's thread to load it (and
  // 0.3 s more for one that should not come).
  auto cover_of = [&](int index, uint32_t* w, uint32_t* h) {
    std::vector<uint8_t> rgba;
    int at_song = 0;
    for (int tries = 0; tries < 200; ++tries) {
      Listen(player, 256);
      if (player.Status().index == index) {
        if (player.Cover(&rgba, w, h, nullptr)) return true;
        if (++at_song > 30) break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return player.Cover(&rgba, w, h, nullptr);
  };
  uint32_t w = 0, h = 0;
  Check(cover_of(0, &w, &h) && w == 8 && h == 4, "covers: the song's own picture over the folder's");
  player.Next();
  Check(cover_of(1, &w, &h) && w == 6 && h == 6, "covers: the folder's cover.png (any case) for a song without one");
  player.Next();
  Check(!cover_of(2, &w, &h) && w == 0, "covers: none in the folder, none shown");
  std::filesystem::remove_all(folder, error);
}
// --- STOP ------------------------------------------------------------------------------------------------------

// A mono float WAV whose sample i is i / 96000 (so a sample tells its place in the song: 0.5 at 1 s).
void WriteRamp(const std::filesystem::path& path, uint32_t frames) {
  Bytes data;
  for (uint32_t i = 0; i < frames; ++i) {
    const float v = float(i) / 96000.0f;
    Put(&data, &v, 4);
  }
  Bytes file;
  PutStr(&file, "RIFF");
  Le32(&file, uint32_t(4 + 8 + 16 + 8 + data.size()));
  PutStr(&file, "WAVE");
  PutStr(&file, "fmt ");
  Le32(&file, 16);
  Le16(&file, 3);
  Le16(&file, 1);
  Le32(&file, 48000);
  Le32(&file, 48000 * 4);
  Le16(&file, 4);
  Le16(&file, 32);
  PutStr(&file, "data");
  Le32(&file, uint32_t(data.size()));
  Put(&file, data.data(), data.size());
  WriteBytes(path, file);
}

// STOP: the place goes back to the song's start at once and stays there while stopped; PLAY plays the song from
// its first sample, not from where STOP was pressed. Also from PAUSE.
void TestStop(const std::filesystem::path& scratch) {
  const std::filesystem::path folder = scratch / "fm4_custom_music_stop";
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder, error);
  WriteRamp(folder / "ramp.wav", 48000 * 4);
  Player player(5);
  player.SetFolder(folder);
  player.WaitScanned(5000);
  for (const bool from_pause : {false, true}) {
    player.Play();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    Listen(player, 48000);  // one second in: samples near 0.5
    if (from_pause) {
      player.Pause();
      Listen(player, 2048);
    }
    player.Stop();
    Check(player.Status().state == PlayState::kStopped && player.Status().position_ms == 0,
          from_pause ? "STOP from PAUSE: 0:00 at once" : "STOP: 0:00 at once");
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    Listen(player, 4096);
    Check(player.Status().position_ms == 0, from_pause ? "STOP from PAUSE: stays at 0:00" : "STOP: stays at 0:00");
    player.Play();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const std::vector<float> out = Listen(player, 4800);
    // Past the 20 ms ramp-in the gain is 1: the sample is the song's own place, near its start (0.1 s = 0.05).
    Check(std::fabs(out[3000] - 3000.0f / 96000.0f) < 1e-4f && player.Status().position_ms <= 110,
          from_pause ? "PLAY after STOP from PAUSE: from the song's first sample" : "PLAY after STOP: from the song's first sample");
    player.Stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
  }
  std::filesystem::remove_all(folder, error);
}
// --- REPEAT ----------------------------------------------------------------------------------------------------

// The song of each `block`-frame stretch of `run` from `from` on (its middle sample; -1 for silence).
std::vector<int> SongsHeard(const std::vector<float>& run, size_t from, size_t block) {
  std::vector<int> songs;
  for (size_t at = from + block / 2; at < run.size(); at += block) songs.push_back(run[at] == 0.0f ? -1 : SongOf(run[at]));
  return songs;
}

// Every sample of run[from, to) is song `song`'s own value (no cut, no gap, no restart's ramp).
bool AllSong(const std::vector<float>& run, size_t from, size_t to, int song) {
  for (size_t i = from; i < std::min(to, run.size()); ++i) {
    if (std::fabs(run[i] - 0.1f * float(song + 1)) > 1e-6f) {
      std::printf("  sample %zu: %f (song %d wanted)\n", i, double(run[i]), song);
      return false;
    }
  }
  return true;
}

bool AllSilent(const std::vector<float>& run, size_t from) {
  return std::all_of(run.begin() + ptrdiff_t(std::min(from, run.size())), run.end(), [](float s) { return s == 0.0f; });
}

// The run as stretches of one song's exact value each (-1 silence, -2 anything else: a fade or a ramp).
struct Stretch {
  int song;
  size_t length;
};
std::vector<Stretch> Stretches(const std::vector<float>& run) {
  std::vector<Stretch> parts;
  for (const float s : run) {
    int song = s == 0.0f ? -1 : -2;
    if (song == -2 && std::fabs(s - 0.1f * float(SongOf(s) + 1)) <= 1e-6f) song = SongOf(s);
    if (!parts.empty() && parts.back().song == song) {
      ++parts.back().length;
    } else {
      parts.push_back({song, 1});
    }
  }
  // A fade or ramp at the start is the jump's own.
  if (parts.size() > 1 && parts.front().song == -2) parts.erase(parts.begin());
  return parts;
}

void PrintStretches(const std::vector<Stretch>& parts) {
  std::printf("  stretches:");
  for (const Stretch& p : parts) std::printf(" %d x %zu", p.song, p.length);
  std::printf("\n");
}

void PrintSongs(const char* what, const std::vector<int>& songs) {
  std::printf("  %s:", what);
  for (int s : songs) std::printf(" %d", s);
  std::printf("\n");
}

// REPEAT: OFF / TRACK / PLAYLIST at a song's end, with SHUFFLE off and on; NEXT / PREVIOUS
// under REPEAT TRACK; changes in the middle of a song (with the next song already decoded ahead) apply at its end
// and never cut it; the default is PLAYLIST.
void TestRepeat(const std::filesystem::path& scratch) {
  const std::filesystem::path folder = scratch / "fm4_custom_music_repeat";
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder, error);
  // Three songs of 0.256 s: the playing one and the next fit in the 0.5 s decoded ahead.
  constexpr size_t kSong = 12288;  // whole 256-frame blocks (Listen reads 256 at a time)
  WriteWav(folder / "a.wav", 48000, 2, uint32_t(kSong), 0.1f, nullptr);
  WriteWav(folder / "b.wav", 48000, 2, uint32_t(kSong), 0.2f, nullptr);
  WriteWav(folder / "c.wav", 48000, 2, uint32_t(kSong), 0.3f, nullptr);
  auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(80)); };

  {  // The default: PLAYLIST, round and round.
    Player player(21);
    Check(player.Status().repeat == Repeat::kPlaylist, "REPEAT: PLAYLIST by default");
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    const std::vector<float> run = Listen(player, kSong * 4);
    Check(AllSong(run, 960, kSong, 0) && AllSong(run, kSong, 2 * kSong, 1) && AllSong(run, 2 * kSong, 3 * kSong, 2) &&
              AllSong(run, 3 * kSong, 4 * kSong, 0),
          "REPEAT PLAYLIST: a, b, c, then a again without a gap");
  }

  {  // TRACK: the song again from its first sample; NEXT / PREVIOUS still step.
    Player player(22);
    player.SetRepeat(Repeat::kTrack);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    const std::vector<float> run = Listen(player, kSong * 3);
    Check(AllSong(run, 960, 3 * kSong, 0) && player.Status().index == 0, "REPEAT TRACK: the song over and over");
    player.Next();
    settle();
    {
      const std::vector<float> after = Listen(player, kSong * 3);
      Check(AllSong(after, 960, after.size(), 1) && player.Status().index == 1,
            "REPEAT TRACK: NEXT steps to the next song, which then repeats");
    }
    player.Previous();
    settle();
    {
      const std::vector<float> after = Listen(player, kSong * 2);
      Check(AllSong(after, 960, after.size(), 0) && player.Status().index == 0,
            "REPEAT TRACK: PREVIOUS steps back, which then repeats");
    }
  }

  {  // OFF: the list once, then stopped at its start; PLAY plays it again; NEXT on the last song goes round.
    Player player(23);
    player.SetRepeat(Repeat::kOff);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    const std::vector<float> run = Listen(player, kSong * 4);
    Check(AllSong(run, 960, kSong, 0) && AllSong(run, kSong, 2 * kSong, 1) && AllSong(run, 2 * kSong, 3 * kSong, 2) &&
              AllSilent(run, 3 * kSong),
          "REPEAT OFF: a, b, c, then silence");
    const PlayerStatus s = player.Status();
    Check(s.state == PlayState::kStopped && s.index == 0 && s.position_ms == 0,
          "REPEAT OFF: stopped after the last song, at the first song's start");
    settle();
    Listen(player, 2048);
    Check(player.Status().state == PlayState::kStopped && player.Status().position_ms == 0,
          "REPEAT OFF: stays stopped");
    player.Play();
    settle();
    {
      const std::vector<float> again = Listen(player, kSong);
      Check(AllSong(again, 960, kSong, 0) && player.Status().state == PlayState::kPlaying,
            "REPEAT OFF: PLAY plays the list from its start");
    }
    player.PlayIndex(2);
    settle();
    Listen(player, 2048);
    player.Next();
    settle();
    {
      const std::vector<float> after = Listen(player, 4096);
      Check(AllSong(after, 960, after.size(), 0) && player.Status().state == PlayState::kPlaying,
            "REPEAT OFF: NEXT on the last song goes round to the first");
    }
  }

  {  // OFF with SHUFFLE: one shuffled round, every song once, then stopped; PLAY deals a new round.
    Player player(24);
    player.SetShuffle(true);
    player.SetRepeat(Repeat::kOff);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    for (int round = 0; round < 2; ++round) {
      player.Play();
      settle();
      const std::vector<float> run = Listen(player, kSong * 4);
      const std::vector<int> songs = SongsHeard(run, 0, kSong);
      std::vector<int> sorted(songs.begin(), songs.begin() + 3);
      std::sort(sorted.begin(), sorted.end());
      const bool once = sorted == std::vector<int>{0, 1, 2} && songs[3] == -1 && AllSilent(run, 3 * kSong);
      if (!once) PrintSongs("heard", songs);
      Check(once, round ? "REPEAT OFF + SHUFFLE: PLAY again, a new round once, then silence"
                        : "REPEAT OFF + SHUFFLE: every song once, then silence");
      Check(player.Status().state == PlayState::kStopped && player.Status().position_ms == 0,
            "REPEAT OFF + SHUFFLE: stopped after the round");
    }
  }

  {  // TRACK + SHUFFLE: the song repeats; NEXT goes on in the shuffled order.
    Player player(25);
    player.SetShuffle(true);
    player.SetRepeat(Repeat::kTrack);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    settle();
    const std::vector<float> run = Listen(player, kSong * 3);
    const int first = player.Status().index;
    Check(first >= 0 && AllSong(run, 960, run.size(), first), "REPEAT TRACK + SHUFFLE: the song over and over");
    player.Next();
    settle();
    const std::vector<float> after = Listen(player, kSong * 2);
    const int second = player.Status().index;
    Check(second >= 0 && second != first && AllSong(after, 960, after.size(), second),
          "REPEAT TRACK + SHUFFLE: NEXT steps to another song, which repeats");
  }

  {  // Changes mid-song: the song plays on uncut and the change applies at its end, the song decoded ahead redone.
    Player player(26);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    Listen(player, 3072);
    settle();  // b decoded ahead by now
    Check(player.Status().buffered >= kSong, "mid-song: the next song is decoded ahead");
    const uint32_t before = player.Status().position_ms;
    player.SetRepeat(Repeat::kTrack);
    settle();
    std::vector<float> run = Listen(player, 1024);
    Check(player.Status().index == 0 && player.Status().position_ms >= before + 15,
          "PLAYLIST > TRACK mid-song: the song goes on from its place, not restarted");
    std::vector<float> rest = Listen(player, kSong - 4096 + kSong);  // a's end, then a again to its end
    Check(AllSong(run, 0, run.size(), 0) && AllSong(rest, 0, rest.size(), 0),
          "PLAYLIST > TRACK mid-song: a plays on uncut, then a again (not b)");
    // TRACK > PLAYLIST in the middle of the repeat: b follows.
    Listen(player, 3072);
    settle();
    player.SetRepeat(Repeat::kPlaylist);
    settle();
    run = Listen(player, kSong - 3072 + kSong);
    Check(AllSong(run, 0, kSong - 3072, 0) && AllSong(run, kSong - 3072, run.size(), 1),
          "TRACK > PLAYLIST mid-song: a plays on, then b");
    // PLAYLIST > OFF on the last song, with the first decoded ahead: stops after it.
    Listen(player, 3072);  // 3072 frames into c
    settle();
    Check(player.Status().index == 2, "mid-song OFF: c plays");
    player.SetRepeat(Repeat::kOff);
    settle();
    run = Listen(player, kSong - 3072 + 4096);
    Check(AllSong(run, 0, kSong - 3072, 2) && AllSilent(run, kSong - 3072),
          "PLAYLIST > OFF on the last song: it plays to its end, then silence");
    Check(player.Status().state == PlayState::kStopped && player.Status().index == 0,
          "PLAYLIST > OFF on the last song: stopped at the list's start");
    // OFF > PLAYLIST on the last song, all of it decoded (the list's end set): a follows after all.
    player.PlayIndex(2);
    settle();
    Listen(player, 3072);
    settle();
    player.SetRepeat(Repeat::kPlaylist);
    settle();
    run = Listen(player, kSong + 2048);
    // (The jump's start: a 10 ms fade of what was decoded before it, so the stretch lengths vary.)
    const std::vector<Stretch> parts = Stretches(run);
    const bool follows = parts.size() == 2 && parts[0].song == 2 && parts[1].song == 0;
    if (!follows) PrintStretches(parts);
    Check(follows && player.Status().state == PlayState::kPlaying, "OFF > PLAYLIST on the last song: a follows");
  }

  {  // SHUFFLE: OFF set on a round's last song after the next round was dealt ahead: the music stops after it.
    Player player(27);
    player.SetShuffle(true);
    player.SetFolder(folder);
    player.WaitScanned(5000);
    player.Play();
    settle();
    const std::vector<float> start = Listen(player, 2 * kSong + 3072);
    settle();  // the third song plays; the next round's first decoded ahead
    const int third = player.Status().index;
    player.SetRepeat(Repeat::kOff);
    settle();
    const std::vector<float> run = Listen(player, kSong - 3072 + 4096);
    std::vector<int> songs = SongsHeard(start, 0, kSong);
    songs.resize(2);
    songs.push_back(third);
    std::vector<int> sorted = songs;
    std::sort(sorted.begin(), sorted.end());
    const bool ok = sorted == std::vector<int>{0, 1, 2} && AllSong(run, 0, kSong - 3072, third) &&
                    AllSilent(run, kSong - 3072);
    if (!ok) PrintSongs("round", songs);
    Check(ok, "SHUFFLE, OFF on the round's last song: it plays to its end, then silence (the dealt round taken back)");
    Check(player.Status().state == PlayState::kStopped, "SHUFFLE, OFF on the round's last song: stopped");
  }
  std::filesystem::remove_all(folder, error);
}
}  // namespace

// --decode <file>...: each file decoded whole and described (frames, rate, channels, a checksum of the samples, the
// level per channel, the tags, the cover's size), to compare with another decoder by hand.
int Decode(int argc, char** argv) {
  for (int i = 2; i < argc; ++i) {
    const std::filesystem::path path = std::filesystem::u8path(argv[i]);
    std::unique_ptr<Decoder> decoder = OpenDecoder(path);
    if (!decoder) {
      std::printf("%s: cannot open\n", argv[i]);
      continue;
    }
    const uint32_t channels = decoder->channels();
    std::vector<float> block(4096 * channels);
    uint64_t frames = 0;
    double sum[2] = {};
    for (;;) {
      const uint64_t got = decoder->Read(block.data(), 4096);
      for (uint64_t f = 0; f < got; ++f) {
        for (uint32_t c = 0; c < std::min<uint32_t>(channels, 2); ++c) {
          sum[c] += double(block[f * channels + c]) * block[f * channels + c];
        }
      }
      frames += got;
      if (got < 4096) break;
    }
    uint64_t length = 0;
    uint32_t rate = 0;
    ReadLength(path, &length, &rate);
    const Tags tags = ReadTags(path, true);
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    DecodePicture(tags.picture, 256, &rgba, &w, &h);
    std::printf("%s: %u ch, %u Hz, decoded %llu frames, length %llu, header length %llu, rms %.5f %.5f, "
                "title \"%s\", artist \"%s\", picture %zu bytes (type %d) -> %ux%u\n",
                argv[i], channels, decoder->rate(), (unsigned long long)frames, (unsigned long long)length,
                (unsigned long long)decoder->frames(), std::sqrt(sum[0] / double(std::max<uint64_t>(frames, 1))),
                std::sqrt(sum[1] / double(std::max<uint64_t>(frames, 1))), tags.title.c_str(), tags.artist.c_str(),
                tags.picture.size(), tags.picture_type, w, h);
  }
  return 0;
}

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--decode") == 0) return Decode(argc, argv);
  const std::filesystem::path scratch = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
  TestTags();
  TestResampler();
  TestPlayer(scratch);
  TestCovers(scratch);
  TestPauseHolds(scratch);
  TestStop(scratch);
  TestRepeat(scratch);
  std::printf("%d of %d checks passed\n", g_checks - g_failures, g_checks);
  return g_failures ? 1 : 0;
}
