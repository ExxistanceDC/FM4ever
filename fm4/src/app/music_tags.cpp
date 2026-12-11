// Song tags and cover art for the custom-music player (app\music_tags.h). The formats as their
// specifications describe them: ID3v2.2 / 2.3 / 2.4 (id3.org), ID3v1, the Vorbis comment (xiph.org), FLAC's
// metadata blocks and Ogg's pages (RFC 3533), RIFF WAVE's LIST INFO chunk.
#include "app/music_tags.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>

#include "app/music_codecs.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

namespace fm4::music {
namespace {

constexpr uint64_t kMaxBlock = 32ull << 20;  // the largest tag block read into memory (a picture with it)

// ---------------------------------------------------------------------------------------------------------------
// Byte sources: the file (ReadTags), or a block of memory (the tests; a tag read whole).

class Source {
 public:
  virtual ~Source() = default;
  virtual size_t Read(void* out, size_t bytes) = 0;
  virtual bool SeekTo(uint64_t position) = 0;
  virtual uint64_t Tell() = 0;
  virtual uint64_t Size() = 0;
  bool ReadExact(void* out, size_t bytes) { return Read(out, bytes) == bytes; }
  bool Skip(uint64_t bytes) { return SeekTo(Tell() + bytes); }
  bool ReadBlock(uint64_t bytes, std::vector<uint8_t>* out) {
    if (bytes > kMaxBlock || bytes > Size() - std::min(Size(), Tell())) return false;
    out->resize(size_t(bytes));
    return bytes == 0 || ReadExact(out->data(), size_t(bytes));
  }
};

class MemorySource final : public Source {
 public:
  MemorySource(const uint8_t* data, size_t size) : data_(data), size_(size) {}
  size_t Read(void* out, size_t bytes) override {
    const size_t n = std::min(bytes, size_ - std::min(size_, pos_));
    if (n) std::memcpy(out, data_ + pos_, n);
    pos_ += n;
    return n;
  }
  bool SeekTo(uint64_t position) override {
    if (position > size_) return false;
    pos_ = size_t(position);
    return true;
  }
  uint64_t Tell() override { return pos_; }
  uint64_t Size() override { return size_; }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t pos_ = 0;
};

class FileSource final : public Source {
 public:
  explicit FileSource(const std::filesystem::path& path) {
#if defined(_WIN32)
    file_ = _wfopen(path.c_str(), L"rb");
#else
    file_ = std::fopen(path.c_str(), "rb");
#endif
    if (file_) {
      std::error_code error;
      size_ = std::filesystem::file_size(path, error);
      if (error) size_ = 0;
    }
  }
  ~FileSource() override {
    if (file_) std::fclose(file_);
  }
  bool ok() const { return file_ != nullptr; }
  size_t Read(void* out, size_t bytes) override { return std::fread(out, 1, bytes, file_); }
  bool SeekTo(uint64_t position) override {
    if (position > size_) return false;
#if defined(_WIN32)
    return _fseeki64(file_, int64_t(position), SEEK_SET) == 0;
#else
    return fseeko(file_, off_t(position), SEEK_SET) == 0;
#endif
  }
  uint64_t Tell() override {
#if defined(_WIN32)
    return uint64_t(_ftelli64(file_));
#else
    return uint64_t(ftello(file_));
#endif
  }
  uint64_t Size() override { return size_; }

 private:
  std::FILE* file_ = nullptr;
  uint64_t size_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------
// Text.

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint32_t Le32(const uint8_t* p) { return uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }
uint32_t SyncSafe(const uint8_t* p) {
  return uint32_t(p[0] & 0x7F) << 21 | uint32_t(p[1] & 0x7F) << 14 | uint32_t(p[2] & 0x7F) << 7 | (p[3] & 0x7F);
}

void AppendUtf8(std::string* out, uint32_t c) {
  if (c < 0x80) {
    out->push_back(char(c));
  } else if (c < 0x800) {
    out->push_back(char(0xC0 | c >> 6));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out->push_back(char(0xE0 | c >> 12));
    out->push_back(char(0x80 | (c >> 6 & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else {
    out->push_back(char(0xF0 | c >> 18));
    out->push_back(char(0x80 | (c >> 12 & 0x3F)));
    out->push_back(char(0x80 | (c >> 6 & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  }
}

std::string Latin1(const uint8_t* p, size_t n) {
  std::string out;
  for (size_t i = 0; i < n && p[i]; ++i) AppendUtf8(&out, p[i]);
  return out;
}

std::string Utf16(const uint8_t* p, size_t n, bool big_endian) {
  std::string out;
  for (size_t i = 0; i + 1 < n; i += 2) {
    uint32_t c = big_endian ? uint32_t(p[i]) << 8 | p[i + 1] : uint32_t(p[i + 1]) << 8 | p[i];
    if (c == 0) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
      const uint32_t low = big_endian ? uint32_t(p[i + 2]) << 8 | p[i + 3] : uint32_t(p[i + 3]) << 8 | p[i + 2];
      if (low >= 0xDC00 && low < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
        i += 2;
      } else {
        c = 0xFFFD;
      }
    } else if (c >= 0xD800 && c < 0xE000) {
      c = 0xFFFD;
    }
    AppendUtf8(&out, c);
  }
  return out;
}

// UTF-8 as given, up to a NUL; bytes that are not UTF-8 are taken as Latin-1.
std::string Utf8(const uint8_t* p, size_t n) {
  size_t end = 0;
  while (end < n && p[end]) ++end;
  bool valid = true;
  for (size_t i = 0; i < end && valid;) {
    const uint8_t c = p[i];
    const size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (!len || i + len > end) {
      valid = false;
      break;
    }
    for (size_t k = 1; k < len; ++k) valid = valid && (p[i + k] & 0xC0) == 0x80;
    i += len;
  }
  return valid ? std::string(reinterpret_cast<const char*>(p), end) : Latin1(p, end);
}

// An ID3v2 text by its encoding byte: 0 Latin-1, 1 UTF-16 with a byte-order mark, 2 UTF-16BE, 3 UTF-8.
std::string Id3Text(uint8_t encoding, const uint8_t* p, size_t n) {
  switch (encoding) {
    case 0:
      return Latin1(p, n);
    case 1:
      if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) return Utf16(p + 2, n - 2, true);
      if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) return Utf16(p + 2, n - 2, false);
      return Utf16(p, n, false);
    case 2:
      return Utf16(p, n, true);
    case 3:
      return Utf8(p, n);
    default:
      return {};
  }
}

// The length of an encoded string up to and including its terminator (one NUL byte, or two aligned for UTF-16).
size_t Id3StringLength(uint8_t encoding, const uint8_t* p, size_t n) {
  if (encoding == 1 || encoding == 2) {
    for (size_t i = 0; i + 1 < n; i += 2) {
      if (!p[i] && !p[i + 1]) return i + 2;
    }
    return n;
  }
  for (size_t i = 0; i < n; ++i) {
    if (!p[i]) return i + 1;
  }
  return n;
}

std::string Trim(std::string text) {
  while (!text.empty() && (text.back() == ' ' || text.back() == '\0' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.pop_back();
  }
  size_t start = 0;
  while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
  return text.substr(start);
}

void TakePicture(Tags* tags, std::vector<uint8_t> picture, int type) {
  if (picture.empty()) return;
  if (tags->picture.empty() || (type == 3 && tags->picture_type != 3)) {
    tags->picture = std::move(picture);
    tags->picture_type = type;
  }
}

void SetIfEmpty(std::string* field, std::string value) {
  value = Trim(std::move(value));
  if (field->empty() && !value.empty()) *field = std::move(value);
}

// ---------------------------------------------------------------------------------------------------------------
// ID3v2.

void Unsynchronise(std::vector<uint8_t>* data) {
  size_t out = 0;
  for (size_t i = 0; i < data->size(); ++i) {
    (*data)[out++] = (*data)[i];
    if ((*data)[i] == 0xFF && i + 1 < data->size() && (*data)[i + 1] == 0x00) ++i;
  }
  data->resize(out);
}

void Id3Frame(const char* id, int major, std::vector<uint8_t>& data, bool want_picture, Tags* tags,
              std::string* band) {
  if (data.empty()) return;
  const bool v22 = major == 2;
  const bool title = v22 ? std::memcmp(id, "TT2", 3) == 0 : std::memcmp(id, "TIT2", 4) == 0;
  const bool artist = v22 ? std::memcmp(id, "TP1", 3) == 0 : std::memcmp(id, "TPE1", 4) == 0;
  const bool band_frame = v22 ? std::memcmp(id, "TP2", 3) == 0 : std::memcmp(id, "TPE2", 4) == 0;
  if (title || artist || band_frame) {
    std::string text = Id3Text(data[0], data.data() + 1, data.size() - 1);
    if (title) SetIfEmpty(&tags->title, text);
    if (artist) SetIfEmpty(&tags->artist, text);
    if (band_frame) SetIfEmpty(band, text);  // the artist when there is no TPE1
    return;
  }
  const bool picture = v22 ? std::memcmp(id, "PIC", 3) == 0 : std::memcmp(id, "APIC", 4) == 0;
  if (!picture || !want_picture) return;
  const uint8_t encoding = data[0];
  size_t at = 1;
  if (v22) {
    at += 3;  // image format, "JPG" / "PNG"
  } else {
    while (at < data.size() && data[at]) ++at;  // MIME type, Latin-1
    ++at;
  }
  if (at >= data.size()) return;
  const int type = data[at++];
  at += Id3StringLength(encoding, data.data() + at, data.size() - std::min(at, data.size()));
  if (at >= data.size()) return;
  TakePicture(tags, std::vector<uint8_t>(data.begin() + ptrdiff_t(at), data.end()), type);
}

bool WantedFrame(const char* id, int major, bool want_picture) {
  if (major == 2) {
    return !std::memcmp(id, "TT2", 3) || !std::memcmp(id, "TP1", 3) || !std::memcmp(id, "TP2", 3) ||
           (want_picture && !std::memcmp(id, "PIC", 3));
  }
  return !std::memcmp(id, "TIT2", 4) || !std::memcmp(id, "TPE1", 4) || !std::memcmp(id, "TPE2", 4) ||
         (want_picture && !std::memcmp(id, "APIC", 4));
}

void Id3FrameLoop(Source& s, uint64_t end, int major, bool want_picture, Tags* tags, std::string* band);

void Id3Frames(Source& s, uint64_t end, int major, bool want_picture, Tags* tags) {
  std::string band;
  Id3FrameLoop(s, end, major, want_picture, tags, &band);
  if (tags->artist.empty()) tags->artist = band;
}

void Id3FrameLoop(Source& s, uint64_t end, int major, bool want_picture, Tags* tags, std::string* band) {
  const size_t header = major == 2 ? 6 : 10;
  while (s.Tell() + header <= end) {
    uint8_t h[10] = {};
    if (!s.ReadExact(h, header)) return;
    if (h[0] == 0) return;  // padding
    char id[5] = {};
    uint32_t size;
    uint8_t flags = 0;
    if (major == 2) {
      std::memcpy(id, h, 3);
      size = uint32_t(h[3]) << 16 | uint32_t(h[4]) << 8 | h[5];
    } else {
      std::memcpy(id, h, 4);
      // ID3v2.4 sizes are sync-safe; some writers put plain sizes there anyway (a byte with its top bit set).
      const bool plain = major == 3 || (h[4] | h[5] | h[6] | h[7]) & 0x80;
      size = plain ? Be32(h + 4) : SyncSafe(h + 4);
      flags = h[9];
    }
    if (size > end - s.Tell()) return;
    if (!WantedFrame(id, major, want_picture)) {
      if (!s.Skip(size)) return;
      continue;
    }
    std::vector<uint8_t> data;
    if (!s.ReadBlock(size, &data)) return;
    if (major == 3) {
      if (flags & 0xC0) continue;  // compressed or encrypted
      if (flags & 0x20) data.erase(data.begin(), data.begin() + std::min<size_t>(1, data.size()));  // group id
    } else if (major == 4) {
      if (flags & 0x0C) continue;  // compressed or encrypted
      if (flags & 0x40) data.erase(data.begin(), data.begin() + std::min<size_t>(1, data.size()));  // group id
      if (flags & 0x01) data.erase(data.begin(), data.begin() + std::min<size_t>(4, data.size()));  // data length
      if (flags & 0x02) Unsynchronise(&data);
    }
    Id3Frame(id, major, data, want_picture, tags, band);
  }
}

// `s` at an "ID3" header: the tag read, `s` left after it. False when there is no tag there.
bool ReadId3v2(Source& s, bool want_picture, Tags* tags) {
  const uint64_t start = s.Tell();
  uint8_t h[10];
  if (!s.ReadExact(h, 10) || std::memcmp(h, "ID3", 3) != 0) {
    s.SeekTo(start);
    return false;
  }
  const int major = h[3];
  const uint8_t flags = h[5];
  const uint64_t size = SyncSafe(h + 6);
  const uint64_t end = std::min<uint64_t>(s.Tell() + size, s.Size());
  if (major >= 2 && major <= 4) {
    if ((flags & 0x80) && major < 4) {
      // The whole tag unsynchronised (ID3v2.2 / 2.3): undone in memory, then read from there.
      std::vector<uint8_t> body;
      if (s.ReadBlock(end - s.Tell(), &body)) {
        Unsynchronise(&body);
        MemorySource m(body.data(), body.size());
        if (major == 3 && (flags & 0x40)) {
          uint8_t e[4];
          if (m.ReadExact(e, 4)) m.Skip(Be32(e));
        }
        Id3Frames(m, body.size(), major, want_picture, tags);
      }
    } else {
      bool ok = true;
      if (major >= 3 && (flags & 0x40)) {  // an extended header
        uint8_t e[4];
        ok = s.ReadExact(e, 4) && (major == 3 ? s.Skip(Be32(e)) : s.Skip(std::max<uint32_t>(SyncSafe(e), 4) - 4));
      }
      if (ok) Id3Frames(s, end, major, want_picture, tags);
    }
  }
  s.SeekTo(end + ((flags & 0x10) && major == 4 ? 10 : 0));  // a v2.4 footer
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Vorbis comment, FLAC, Ogg, WAV.

bool KeyIs(const uint8_t* p, size_t n, const char* key) {
  const size_t k = std::strlen(key);
  if (n <= k || p[k] != '=') return false;
  for (size_t i = 0; i < k; ++i) {
    if (std::toupper(p[i]) != key[i]) return false;
  }
  return true;
}

std::vector<uint8_t> Base64(const uint8_t* p, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n * 3 / 4);
  uint32_t bits = 0;
  int count = 0;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t c = p[i];
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+' || c == '-') v = 62;
    else if (c == '/' || c == '_') v = 63;
    else continue;  // '=', line breaks
    bits = bits << 6 | uint32_t(v);
    count += 6;
    if (count >= 8) {
      count -= 8;
      out.push_back(uint8_t(bits >> count));
    }
  }
  return out;
}

void ReadFlac(Source& s, bool want_picture, Tags* tags) {
  if (s.Tell() == 0) ReadId3v2(s, want_picture, tags);  // rare, but allowed before "fLaC"
  uint8_t magic[4];
  if (!s.ReadExact(magic, 4) || std::memcmp(magic, "fLaC", 4) != 0) return;
  for (int blocks = 0; blocks < 1024; ++blocks) {
    uint8_t h[4];
    if (!s.ReadExact(h, 4)) return;
    const bool last = h[0] & 0x80;
    const int type = h[0] & 0x7F;
    const uint32_t size = uint32_t(h[1]) << 16 | uint32_t(h[2]) << 8 | h[3];
    if (type == 4 || (type == 6 && want_picture)) {
      std::vector<uint8_t> block;
      if (!s.ReadBlock(size, &block)) return;
      if (type == 4) {
        ParseVorbisComment(block.data(), block.size(), want_picture, tags);
      } else {
        std::vector<uint8_t> picture;
        int picture_type = -1;
        if (ParseFlacPicture(block.data(), block.size(), &picture, &picture_type)) {
          TakePicture(tags, std::move(picture), picture_type);
        }
      }
    } else if (!s.Skip(size)) {
      return;
    }
    if (last || type == 127) return;
  }
}

// The second packet of the first logical stream (Vorbis's comment header), from the start of an Ogg file.
void ReadOgg(Source& s, bool want_picture, Tags* tags) {
  uint32_t serial = 0;
  bool have_serial = false;
  int packet = 0;
  std::vector<uint8_t> data;
  for (int pages = 0; pages < 4096; ++pages) {
    uint8_t h[27];
    if (!s.ReadExact(h, 27) || std::memcmp(h, "OggS", 4) != 0) return;
    const uint32_t page_serial = Le32(h + 14);
    uint8_t lacing[255];
    const int segments = h[26];
    if (!s.ReadExact(lacing, size_t(segments))) return;
    if (!have_serial) {
      serial = page_serial;
      have_serial = true;
    }
    if (page_serial != serial) {
      uint32_t body = 0;
      for (int i = 0; i < segments; ++i) body += lacing[i];
      if (!s.Skip(body)) return;
      continue;
    }
    for (int i = 0; i < segments; ++i) {
      const uint8_t n = lacing[i];
      if (packet == 1) {
        if (data.size() + n > kMaxBlock) return;
        const size_t at = data.size();
        data.resize(at + n);
        if (n && !s.ReadExact(data.data() + at, n)) return;
      } else if (n && !s.Skip(n)) {
        return;
      }
      if (n < 255) {  // the packet ends here
        if (packet == 1) {
          if (data.size() > 7 && data[0] == 3 && std::memcmp(data.data() + 1, "vorbis", 6) == 0) {
            ParseVorbisComment(data.data() + 7, data.size() - 7, want_picture, tags);
          }
          return;
        }
        ++packet;
      }
    }
  }
}

void ReadWav(Source& s, bool want_picture, Tags* tags) {
  uint8_t h[12];
  if (!s.ReadExact(h, 12) || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0) return;
  const uint64_t end = std::min<uint64_t>(s.Size(), 8ull + Le32(h + 4));
  while (s.Tell() + 8 <= end) {
    uint8_t c[8];
    if (!s.ReadExact(c, 8)) return;
    const uint32_t size = Le32(c + 4);
    const uint64_t next = s.Tell() + size + (size & 1);
    if (std::memcmp(c, "LIST", 4) == 0 && size >= 4) {
      uint8_t type[4];
      if (!s.ReadExact(type, 4)) return;
      if (std::memcmp(type, "INFO", 4) == 0) {
        const uint64_t list_end = std::min(next, end);
        while (s.Tell() + 8 <= list_end) {
          uint8_t sub[8];
          if (!s.ReadExact(sub, 8)) return;
          const uint32_t sub_size = Le32(sub + 4);
          const uint64_t sub_next = s.Tell() + sub_size + (sub_size & 1);
          const bool title = std::memcmp(sub, "INAM", 4) == 0;
          const bool artist = std::memcmp(sub, "IART", 4) == 0;
          if (title || artist) {
            std::vector<uint8_t> text;
            if (!s.ReadBlock(sub_size, &text)) return;
            SetIfEmpty(title ? &tags->title : &tags->artist, Utf8(text.data(), text.size()));
          }
          if (!s.SeekTo(sub_next)) return;
        }
      }
    } else if (std::memcmp(c, "id3 ", 4) == 0 || std::memcmp(c, "ID3 ", 4) == 0) {
      std::vector<uint8_t> block;
      if (!s.ReadBlock(size, &block)) return;
      ParseId3v2(block.data(), block.size(), want_picture, tags);
    }
    if (!s.SeekTo(next)) return;
  }
}

void ReadMp3(Source& s, bool want_picture, Tags* tags) {
  ReadId3v2(s, want_picture, tags);
  if ((tags->title.empty() || tags->artist.empty()) && s.Size() >= 128 && s.SeekTo(s.Size() - 128)) {
    uint8_t v1[128];
    if (s.ReadExact(v1, 128)) ParseId3v1(v1, 128, tags);
  }
}

void ReadAny(Source& s, Format format, bool want_picture, Tags* tags) {
  switch (format) {
    case Format::kMp3:
      ReadMp3(s, want_picture, tags);
      break;
    case Format::kFlac:
      ReadFlac(s, want_picture, tags);
      break;
    case Format::kOgg:
      ReadOgg(s, want_picture, tags);
      break;
    case Format::kWav:
      ReadWav(s, want_picture, tags);
      break;
    default:
      break;
  }
}

}  // namespace

void ParseId3v2(const uint8_t* data, size_t size, bool want_picture, Tags* tags) {
  MemorySource s(data, size);
  ReadId3v2(s, want_picture, tags);
}

void ParseId3v1(const uint8_t* data, size_t size, Tags* tags) {
  if (size < 128 || std::memcmp(data, "TAG", 3) != 0) return;
  SetIfEmpty(&tags->title, Latin1(data + 3, 30));
  SetIfEmpty(&tags->artist, Latin1(data + 33, 30));
}

void ParseVorbisComment(const uint8_t* data, size_t size, bool want_picture, Tags* tags) {
  size_t at = 0;
  auto u32 = [&](uint32_t* v) {
    if (at + 4 > size) return false;
    *v = Le32(data + at);
    at += 4;
    return true;
  };
  uint32_t vendor = 0, count = 0;
  if (!u32(&vendor) || vendor > size - at) return;
  at += vendor;
  if (!u32(&count)) return;
  std::string album_artist;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t n = 0;
    if (!u32(&n) || n > size - at) return;
    const uint8_t* p = data + at;
    at += n;
    if (KeyIs(p, n, "TITLE")) {
      SetIfEmpty(&tags->title, Utf8(p + 6, n - 6));
    } else if (KeyIs(p, n, "ARTIST")) {
      SetIfEmpty(&tags->artist, Utf8(p + 7, n - 7));
    } else if (KeyIs(p, n, "ALBUMARTIST")) {
      if (album_artist.empty()) album_artist = Trim(Utf8(p + 12, n - 12));
    } else if (want_picture && KeyIs(p, n, "METADATA_BLOCK_PICTURE")) {
      const std::vector<uint8_t> block = Base64(p + 23, n - 23);
      std::vector<uint8_t> picture;
      int type = -1;
      if (ParseFlacPicture(block.data(), block.size(), &picture, &type)) TakePicture(tags, std::move(picture), type);
    } else if (want_picture && KeyIs(p, n, "COVERART")) {
      TakePicture(tags, Base64(p + 9, n - 9), 0);
    }
  }
  if (tags->artist.empty()) tags->artist = album_artist;
}

bool ParseFlacPicture(const uint8_t* data, size_t size, std::vector<uint8_t>* picture, int* type) {
  size_t at = 0;
  auto u32 = [&](uint32_t* v) {
    if (at + 4 > size) return false;
    *v = Be32(data + at);
    at += 4;
    return true;
  };
  uint32_t picture_type = 0, mime = 0, description = 0, skip = 0, length = 0;
  if (!u32(&picture_type) || !u32(&mime) || mime > size - at) return false;
  at += mime;
  if (!u32(&description) || description > size - at) return false;
  at += description;
  for (int i = 0; i < 4; ++i) {
    if (!u32(&skip)) return false;  // width, height, depth, colours
  }
  if (!u32(&length) || length > size - at || length == 0) return false;
  picture->assign(data + at, data + at + length);
  *type = int(picture_type);
  return true;
}

Tags ParseFile(const uint8_t* data, size_t size, int format, bool want_picture) {
  Tags tags;
  MemorySource s(data, size);
  ReadAny(s, Format(format), want_picture, &tags);
  return tags;
}

Tags ReadTags(const std::filesystem::path& path, bool want_picture) {
  Tags tags;
  FileSource s(path);
  if (s.ok()) ReadAny(s, FormatOf(path), want_picture, &tags);
  return tags;
}

int FolderPictureRank(const std::filesystem::path& file) {
  // The name in lower case (a name Windows can't convert to UTF-8 is no cover's), split at its extension.
  const std::u8string u8 = file.filename().u8string();
  std::string name(u8.begin(), u8.end());
  for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
  const size_t dot = name.rfind('.');
  if (dot == std::string::npos) return -1;
  const std::string ext = name.substr(dot + 1), stem = name.substr(0, dot);
  if (ext != "jpg" && ext != "jpeg" && ext != "png") return -1;
  if (stem == "cover") return 0;
  if (stem == "folder") return 1;
  if (stem == "front") return 2;
  if (stem == "album") return 3;
  if (stem == "albumart") return 4;
  // Windows Media Player's own, hidden: AlbumArt_{<guid>}_Large.jpg, AlbumArt_{<guid>}_Small.jpg, AlbumArtSmall.jpg.
  const bool wmp = stem.rfind("albumart_{", 0) == 0;
  if (wmp && stem.size() > 6 && stem.compare(stem.size() - 6, 6, "_large") == 0) return 5;
  if (stem == "albumartsmall") return 6;
  if (wmp && stem.size() > 6 && stem.compare(stem.size() - 6, 6, "_small") == 0) return 7;
  return kAnyPicture;
}

std::filesystem::path PickFolderPicture(const std::vector<std::filesystem::path>& files) {
  std::filesystem::path best, only;
  int best_rank = kAnyPicture;
  int pictures = 0;
  for (const std::filesystem::path& file : files) {
    const int rank = FolderPictureRank(file);
    if (rank < 0) continue;
    ++pictures;
    only = file;
    // Ties (cover.jpg and cover.png) go to the first in name order, so the pick doesn't depend on the listing.
    if (rank < best_rank || (rank == best_rank && rank != kAnyPicture && file.filename() < best.filename())) {
      best = file;
      best_rank = rank;
    }
  }
  if (!best.empty()) return best;
  return pictures == 1 ? only : std::filesystem::path();  // a folder's only picture is its cover
}

std::filesystem::path FolderPicturePath(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> files;
  std::error_code error;
  std::filesystem::directory_iterator it(folder, error);  // hidden files too (WMP's are)
  for (; !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
    std::error_code type_error;
    if (it->is_regular_file(type_error)) files.push_back(it->path());
  }
  return PickFolderPicture(files);
}

std::vector<uint8_t> FolderPicture(const std::filesystem::path& song) {
  std::vector<uint8_t> data;
  const std::filesystem::path best = FolderPicturePath(song.parent_path());
  if (best.empty()) return data;
  FileSource s(best);
  if (!s.ok() || !s.ReadBlock(s.Size(), &data)) data.clear();
  return data;
}
bool DecodePicture(const std::vector<uint8_t>& encoded, uint32_t max_side, std::vector<uint8_t>* rgba,
                   uint32_t* width, uint32_t* height) {
  rgba->clear();
  *width = *height = 0;
  if (encoded.empty() || encoded.size() > INT32_MAX || max_side == 0) return false;
  int w = 0, h = 0, n = 0;
  stbi_uc* pixels = stbi_load_from_memory(encoded.data(), int(encoded.size()), &w, &h, &n, 4);
  if (!pixels) return false;
  std::unique_ptr<stbi_uc, void (*)(void*)> owner(pixels, stbi_image_free);
  if (w <= 0 || h <= 0) return false;
  const uint32_t sw = uint32_t(w), sh = uint32_t(h);
  const uint32_t step = std::max<uint32_t>(1, (std::max(sw, sh) + max_side - 1) / max_side);
  const uint32_t dw = std::max<uint32_t>(1, sw / step), dh = std::max<uint32_t>(1, sh / step);
  rgba->resize(size_t(dw) * dh * 4);
  for (uint32_t y = 0; y < dh; ++y) {
    for (uint32_t x = 0; x < dw; ++x) {
      uint32_t sum[4] = {};
      for (uint32_t yy = 0; yy < step; ++yy) {
        const stbi_uc* row = pixels + (size_t(y * step + yy) * sw + size_t(x) * step) * 4;
        for (uint32_t xx = 0; xx < step; ++xx) {
          for (int c = 0; c < 4; ++c) sum[c] += row[xx * 4 + c];
        }
      }
      uint8_t* out = rgba->data() + (size_t(y) * dw + x) * 4;
      for (int c = 0; c < 4; ++c) out[c] = uint8_t((sum[c] + step * step / 2) / (step * step));
    }
  }
  *width = dw;
  *height = dh;
  return true;
}

std::string TitleFromFileName(const std::filesystem::path& path) {
  const auto u8 = path.stem().u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

}  // namespace fm4::music
