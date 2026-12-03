#include "vulkan/spirv_cache.h"

#include <cerrno>
#include <cstring>

#include <xxhash.h>

#include "exec/path_text.h"

#ifdef _WIN32
#include <io.h>
#include <share.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

namespace renderer::vulkan {

namespace {

constexpr char kMagic[8] = {'F', 'M', '4', 'P', 'S', 'P', 'V', '\0'};
constexpr size_t kHeader = 24;      // magic, format, reserved, stamp
constexpr size_t kRecordHead = 28;  // key, check, stage, words, output bytes
constexpr uint32_t kMaxWords = 1u << 22;  // 16 MB of SPIR-V
constexpr uint32_t kMaxOutputs = 1u << 16;

template <typename T>
void Put(std::vector<uint8_t>& out, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <typename T>
T Get(const uint8_t* data) {
  T value;
  std::memcpy(&value, data, sizeof(T));
  return value;
}

enum class OpenMode { kUpdate, kCreate, kRead };

std::FILE* OpenPath(const std::filesystem::path& path, OpenMode mode) {
#ifdef _WIN32
  // Other processes may read but not write while this one holds the file.
  switch (mode) {
    case OpenMode::kUpdate:
      return _wfsopen(path.c_str(), L"r+b", _SH_DENYWR);
    case OpenMode::kCreate:
      return _wfsopen(path.c_str(), L"w+b", _SH_DENYWR);
    default:
      return _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
  }
#else
  return std::fopen(path.c_str(), mode == OpenMode::kUpdate   ? "r+b"
                                   : mode == OpenMode::kCreate ? "w+b"
                                                               : "rb");
#endif
}

bool Seek(std::FILE* file, uint64_t offset) {
#ifdef _WIN32
  return _fseeki64(file, int64_t(offset), SEEK_SET) == 0;
#else
  return fseeko(file, off_t(offset), SEEK_SET) == 0;
#endif
}

uint64_t SizeOf(std::FILE* file) {
#ifdef _WIN32
  if (_fseeki64(file, 0, SEEK_END) != 0) return 0;
  const int64_t size = _ftelli64(file);
#else
  if (fseeko(file, 0, SEEK_END) != 0) return 0;
  const int64_t size = int64_t(ftello(file));
#endif
  return size > 0 ? uint64_t(size) : 0;
}

bool Truncate(std::FILE* file, uint64_t size) {
  std::fflush(file);
#ifdef _WIN32
  return _chsize_s(_fileno(file), int64_t(size)) == 0;
#else
  return ftruncate(fileno(file), off_t(size)) == 0;
#endif
}

std::vector<uint8_t> Header(uint64_t stamp) {
  std::vector<uint8_t> header(kMagic, kMagic + 8);
  Put(header, SpirvCache::kFormat);
  Put(header, uint32_t(0));
  Put(header, stamp);
  return header;
}

}  // namespace

SpirvCache::~SpirvCache() {
  if (file_) std::fclose(file_);
}

bool SpirvCache::Open(const std::filesystem::path& directory, uint64_t stamp) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  const std::filesystem::path path = directory / kFile;
  const std::vector<uint8_t> header = Header(stamp);
  std::FILE* file = OpenPath(path, OpenMode::kUpdate);
  if (!file && errno == ENOENT) file = OpenPath(path, OpenMode::kCreate);
  if (!file) {
    read_only_ = true;
    file = OpenPath(path, OpenMode::kRead);
    if (!file) {
      open_report_ = "cannot open " + PathText(path);
      return false;
    }
  }
  uint64_t size = SizeOf(file);
  uint8_t head[kHeader] = {};
  bool header_ok = false;
  if (size >= kHeader && Seek(file, 0) && std::fread(head, 1, kHeader, file) == kHeader) {
    header_ok = std::memcmp(head, header.data(), kHeader) == 0;
  }
  std::string note;
  if (size == 0) {
    if (!read_only_) {
      std::rewind(file);
      std::fwrite(header.data(), 1, header.size(), file);
      std::fflush(file);
      size = kHeader;
    }
  } else if (!header_ok) {
    if (read_only_) {
      file_ = file;
      open_report_ = "0 shaders; of another version (ignored, read-only)";
      index_.clear();
      return true;
    }
    // Another format, dxbc-spirv or device: set aside (one generation kept) and start empty.
    std::fclose(file);
    std::filesystem::path stale = path;
    stale += ".stale";
    std::filesystem::remove(stale, error);
    std::filesystem::rename(path, stale, error);
    file = OpenPath(path, OpenMode::kCreate);
    if (!file) {
      open_report_ = "cannot make " + PathText(path);
      return false;
    }
    std::fwrite(header.data(), 1, header.size(), file);
    std::fflush(file);
    size = kHeader;
    note = "; set the old file (another converter, device or format) aside as " + PathText(stale.filename());
  }
  // The records' heads, up to the first short or impossible one.
  uint64_t position = kHeader;
  uint8_t record[kRecordHead];
  while (size - position >= kRecordHead + 8 && Seek(file, position) &&
         std::fread(record, 1, kRecordHead, file) == kRecordHead) {
    const uint64_t key = Get<uint64_t>(record);
    const uint64_t check = Get<uint64_t>(record + 8);
    const uint32_t stage = Get<uint32_t>(record + 16);
    const uint32_t words = Get<uint32_t>(record + 20);
    const uint32_t outputs = Get<uint32_t>(record + 24);
    if (!stage || !words || words > kMaxWords || outputs > kMaxOutputs) break;
    const uint64_t length = kRecordHead + uint64_t(words) * 4 + outputs + 8;
    if (size - position < length) break;
    index_[key] = Place{position, check, uint32_t(length)};
    position += length;
  }
  if (position < size) {
    if (!read_only_ && Truncate(file, position)) {
      note += "; cut " + std::to_string(size - position) + " bytes of a torn or bad record from the end";
    } else {
      note += "; a torn or bad record at byte " + std::to_string(position);
    }
  }
  end_ = position;
  file_ = file;
  stats_.records = index_.size();
  stats_.bytes = end_;
  open_report_ = std::to_string(index_.size()) + " shaders (" + std::to_string((end_ + 1023) / 1024) +
                 " KB)" + (read_only_ ? "; read-only (another process holds it, or no access)" : "") + note;
  return true;
}

bool SpirvCache::Find(uint64_t key, uint64_t check, Entry* out) {
  std::lock_guard lock(mutex_);
  const auto it = index_.find(key);
  if (it == index_.end() || it->second.check != check || !file_) return false;
  const Place place = it->second;
  std::vector<uint8_t> data(place.length);
  const bool read = Seek(file_, place.offset) && std::fread(data.data(), 1, data.size(), file_) == data.size();
  const size_t body = data.size() - 8;
  if (!read || XXH3_64bits(data.data(), body) != Get<uint64_t>(data.data() + body) ||
      Get<uint64_t>(data.data()) != key || Get<uint64_t>(data.data() + 8) != check) {
    ++stats_.bad;
    index_.erase(it);
    return false;
  }
  const uint32_t words = Get<uint32_t>(data.data() + 20);
  const uint32_t outputs = Get<uint32_t>(data.data() + 24);
  out->stage = Get<uint32_t>(data.data() + 16);
  out->spirv.resize(words);
  std::memcpy(out->spirv.data(), data.data() + kRecordHead, size_t(words) * 4);
  const uint8_t* map = data.data() + kRecordHead + size_t(words) * 4;
  out->outputs.assign(map, map + outputs);
  ++stats_.hits;
  return true;
}

void SpirvCache::Add(uint64_t key, uint64_t check, uint32_t stage, const std::vector<uint32_t>& spirv,
                     const std::vector<uint8_t>& outputs) {
  if (!stage || spirv.empty() || spirv.size() > kMaxWords || outputs.size() > kMaxOutputs) return;
  std::vector<uint8_t> record;
  record.reserve(kRecordHead + spirv.size() * 4 + outputs.size() + 8);
  Put(record, key);
  Put(record, check);
  Put(record, stage);
  Put(record, uint32_t(spirv.size()));
  Put(record, uint32_t(outputs.size()));
  const auto* words = reinterpret_cast<const uint8_t*>(spirv.data());
  record.insert(record.end(), words, words + spirv.size() * 4);
  record.insert(record.end(), outputs.begin(), outputs.end());
  Put(record, uint64_t(XXH3_64bits(record.data(), record.size())));
  std::lock_guard lock(mutex_);
  if (read_only_ || !file_) return;
  if (const auto it = index_.find(key); it != index_.end() && it->second.check == check) return;
  if (!Seek(file_, end_) || std::fwrite(record.data(), 1, record.size(), file_) != record.size()) {
    // A full disk or a failing one: nothing more is written this session (what is there stays).
    std::fflush(file_);
    Truncate(file_, end_);
    read_only_ = true;
    return;
  }
  std::fflush(file_);
  index_[key] = Place{end_, check, uint32_t(record.size())};
  end_ += record.size();
  ++stats_.added;
  stats_.records = index_.size();
  stats_.bytes = end_;
}

SpirvCache::Stats SpirvCache::stats() {
  std::lock_guard lock(mutex_);
  return stats_;
}

}  // namespace renderer::vulkan
