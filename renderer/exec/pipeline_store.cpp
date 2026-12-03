#include "exec/pipeline_store.h"

#include <cerrno>
#include <chrono>
#include <cstring>

#include <xxhash.h>

#include "exec/path_text.h"

#ifdef _WIN32
#include <io.h>
#include <share.h>
#else
#include <unistd.h>
#endif

namespace renderer::exec {

namespace {

constexpr char kShaderMagic[8] = {'F', 'M', '4', 'P', 'U', 'C', 'D', '\0'};
constexpr char kKeyMagic[8] = {'F', 'M', '4', 'P', 'K', 'E', 'Y', '\0'};
constexpr size_t kShaderRecordHead = 16;  // hash, dwords, stage
constexpr uint32_t kMaxShaderDwords = 1u << 16;
constexpr size_t kKeyRecord = sizeof(PipelineKey) + 8;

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
  // Other processes may read but not write while this process holds the file.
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

bool Truncate(std::FILE* file, uint64_t size) {
  std::fflush(file);
#ifdef _WIN32
  return _chsize_s(_fileno(file), int64_t(size)) == 0;
#else
  return ftruncate(fileno(file), off_t(size)) == 0;
#endif
}

}  // namespace

PipelineStore::~PipelineStore() {
  if (writer_.joinable()) {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    writer_.join();
  }
  if (shader_file_) std::fclose(shader_file_);
  if (key_file_) std::fclose(key_file_);
}

bool PipelineStore::Open(const std::filesystem::path& directory, KeyStamp stamp) {
  directory_ = directory;
  stamp_ = stamp;
  std::error_code error;
  std::filesystem::create_directories(directory, error);

  std::vector<uint8_t> shader_header(kShaderMagic, kShaderMagic + 8);
  Put(shader_header, kFormat);
  Put(shader_header, uint32_t(0));
  const std::vector<uint8_t> key_header = KeyFileHeader(stamp);

  shader_file_ = OpenFile(kShaderFile, shader_header, &PipelineStore::ParseShaders);
  key_file_ = OpenFile(kKeyFile, key_header, &PipelineStore::ParseKeys);
  if (!shader_file_ || !key_file_) read_only_ = true;
  std::string report = std::to_string(keys_.size()) + " pipeline keys, " +
                       std::to_string(shaders_.size()) + " shaders (" +
                       std::to_string((ucode_bytes_ + 1023) / 1024) + " KB of microcode)";
  if (!shader_file_ && !key_file_) {
    open_report_ = "cannot open " + PathText(directory) + open_report_;
    return false;
  }
  if (read_only_) report += "; read-only (another process holds it, or no access)";
  open_report_ = report + open_report_;
  if (!read_only_) writer_ = std::thread(&PipelineStore::WriterMain, this);
  return true;
}

std::vector<uint8_t> PipelineStore::KeyFileHeader(KeyStamp stamp) {
  std::vector<uint8_t> header(kKeyMagic, kKeyMagic + 8);
  Put(header, kFormat);
  Put(header, uint32_t(sizeof(PipelineKey)));
  Put(header, stamp.modification_version);
  Put(header, stamp.derivation_version);
  Put(header, uint64_t(0));
  return header;
}

bool PipelineStore::ReadKeyFile(const std::filesystem::path& path, KeyStamp stamp,
                                std::vector<PipelineKey>& keys, std::string& report) {
  keys.clear();
  std::FILE* file = OpenPath(path, OpenMode::kRead);
  if (!file) {
    report = "no file " + PathText(path);
    return false;
  }
  std::vector<uint8_t> data;
  if (std::fseek(file, 0, SEEK_END) == 0) {
    const long size = std::ftell(file);
    if (size > 0) {
      data.resize(size_t(size));
      std::rewind(file);
      data.resize(std::fread(data.data(), 1, data.size(), file));
    }
  }
  std::fclose(file);
  const std::vector<uint8_t> header = KeyFileHeader(stamp);
  if (data.size() < header.size() || std::memcmp(data.data(), header.data(), header.size()) != 0) {
    report = PathText(path) + " is of another format or version (ignored)";
    return false;
  }
  std::unordered_set<PipelineKey, PipelineKeyHash> seen;
  size_t position = header.size();
  for (; data.size() - position >= kKeyRecord; position += kKeyRecord) {
    const uint8_t* record = data.data() + position;
    if (XXH3_64bits(record, sizeof(PipelineKey)) != Get<uint64_t>(record + sizeof(PipelineKey))) {
      break;
    }
    const PipelineKey key = Get<PipelineKey>(record);
    if (seen.insert(key).second) keys.push_back(key);
  }
  report = std::to_string(keys.size()) + " pipeline keys";
  if (position < data.size()) {
    report += "; a torn or bad record at byte " + std::to_string(position) + " (the rest ignored)";
  }
  return true;
}

std::FILE* PipelineStore::OpenFile(const char* name, const std::vector<uint8_t>& header,
                                   size_t (PipelineStore::*parse)(const uint8_t*, size_t)) {
  const std::filesystem::path path = directory_ / name;
  bool writable = !read_only_;
  std::FILE* file = nullptr;
  if (writable) {
    file = OpenPath(path, OpenMode::kUpdate);
    if (!file && errno == ENOENT) file = OpenPath(path, OpenMode::kCreate);
    if (!file) writable = false;
  }
  if (!file) {
    read_only_ = true;
    file = OpenPath(path, OpenMode::kRead);
    if (!file) return nullptr;
  }
  std::vector<uint8_t> data;
  if (std::fseek(file, 0, SEEK_END) == 0) {
    const long size = std::ftell(file);
    if (size > 0) {
      data.resize(size_t(size));
      std::rewind(file);
      data.resize(std::fread(data.data(), 1, data.size(), file));
    }
  }
  const bool header_ok = data.size() >= header.size() &&
                         std::memcmp(data.data(), header.data(), header.size()) == 0;
  if (data.empty()) {
    if (writable) {
      std::rewind(file);
      std::fwrite(header.data(), 1, header.size(), file);
      std::fflush(file);
    }
  } else if (!header_ok) {
    // Another format or version: set aside (one generation kept) and start empty.
    if (!writable) {
      open_report_ += std::string("; ") + name + " is of another version (ignored)";
      return file;
    }
    std::fclose(file);
    std::filesystem::path stale = path;
    stale += ".stale";
    std::error_code error;
    std::filesystem::remove(stale, error);
    std::filesystem::rename(path, stale, error);
    file = OpenPath(path, OpenMode::kCreate);
    if (!file) return nullptr;
    std::fwrite(header.data(), 1, header.size(), file);
    std::fflush(file);
    open_report_ += std::string("; set ") + name + " (another format or version) aside as " +
                    PathText(stale.filename());
  } else {
    const size_t valid =
        header.size() + (this->*parse)(data.data() + header.size(), data.size() - header.size());
    if (valid < data.size()) {
      if (writable && Truncate(file, valid)) {
        open_report_ += std::string("; cut ") + std::to_string(data.size() - valid) +
                        " bytes of a torn or bad record from the end of " + name;
      } else {
        open_report_ += std::string("; ") + name + " has a torn or bad record at byte " +
                        std::to_string(valid);
      }
    }
  }
  std::fseek(file, 0, SEEK_END);
  return file;
}

size_t PipelineStore::ParseShaders(const uint8_t* data, size_t size) {
  size_t position = 0;
  while (size - position >= kShaderRecordHead + 8) {
    const uint8_t* record = data + position;
    const uint64_t hash = Get<uint64_t>(record);
    const uint32_t dwords = Get<uint32_t>(record + 8);
    const uint32_t stage = Get<uint32_t>(record + 12);
    if (stage > 1 || !dwords || dwords > kMaxShaderDwords) break;
    const size_t length = kShaderRecordHead + size_t(dwords) * 4;
    if (size - position < length + 8) break;
    if (XXH3_64bits(record, length) != Get<uint64_t>(record + length)) break;
    if (shader_ids_.insert(ShaderId{hash, stage}).second) {
      Shader& shader = shaders_.emplace_back();
      shader.hash = hash;
      shader.stage = stage;
      shader.ucode.resize(dwords);
      std::memcpy(shader.ucode.data(), record + kShaderRecordHead, size_t(dwords) * 4);
      ucode_bytes_ += uint64_t(dwords) * 4;
    }
    position += length + 8;
  }
  return position;
}

size_t PipelineStore::ParseKeys(const uint8_t* data, size_t size) {
  size_t position = 0;
  while (size - position >= kKeyRecord) {
    const uint8_t* record = data + position;
    if (XXH3_64bits(record, sizeof(PipelineKey)) != Get<uint64_t>(record + sizeof(PipelineKey))) {
      break;
    }
    const PipelineKey key = Get<PipelineKey>(record);
    if (key_set_.insert(key).second) keys_.push_back(key);
    position += kKeyRecord;
  }
  return position;
}

bool PipelineStore::AddShader(uint64_t hash, uint32_t stage, const uint32_t* ucode, uint32_t dwords) {
  if (!dwords || dwords > kMaxShaderDwords || stage > 1) return false;
  if (!shader_ids_.insert(ShaderId{hash, stage}).second) return false;
  Shader& shader = shaders_.emplace_back();
  shader.hash = hash;
  shader.stage = stage;
  shader.ucode.assign(ucode, ucode + dwords);
  ucode_bytes_ += uint64_t(dwords) * 4;
  ++added_shaders_;
  if (read_only_) return true;
  std::vector<uint8_t> record;
  record.reserve(kShaderRecordHead + size_t(dwords) * 4 + 8);
  Put(record, hash);
  Put(record, dwords);
  Put(record, stage);
  const auto* bytes = reinterpret_cast<const uint8_t*>(ucode);
  record.insert(record.end(), bytes, bytes + size_t(dwords) * 4);
  Put(record, uint64_t(XXH3_64bits(record.data(), record.size())));
  {
    std::lock_guard lock(mutex_);
    pending_shaders_.insert(pending_shaders_.end(), record.begin(), record.end());
  }
  wake_.notify_one();
  return true;
}

bool PipelineStore::AddKey(const PipelineKey& key) {
  if (!key_set_.insert(key).second) return false;
  keys_.push_back(key);
  ++added_keys_;
  if (read_only_) return true;
  {
    std::lock_guard lock(mutex_);
    Put(pending_keys_, key);
    Put(pending_keys_, uint64_t(XXH3_64bits(&key, sizeof(key))));
  }
  wake_.notify_one();
  return true;
}

void PipelineStore::Flush() {
  if (read_only_) return;
  std::unique_lock lock(mutex_);
  WritePending(lock);
}

void PipelineStore::WritePending(std::unique_lock<std::mutex>& lock) {
  // Taken under the lock and written outside it, one writer at a time (Flush and the writer
  // thread) so batches stay in order; shaders go first so a key never precedes its shaders.
  lock.unlock();
  std::lock_guard write(write_mutex_);
  std::vector<uint8_t> shaders, keys;
  lock.lock();
  shaders.swap(pending_shaders_);
  keys.swap(pending_keys_);
  lock.unlock();
  if (!shaders.empty() && shader_file_) {
    std::fwrite(shaders.data(), 1, shaders.size(), shader_file_);
    std::fflush(shader_file_);
  }
  if (!keys.empty() && key_file_) {
    std::fwrite(keys.data(), 1, keys.size(), key_file_);
    std::fflush(key_file_);
  }
  lock.lock();
}

void PipelineStore::WriterMain() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stop_ || !pending_shaders_.empty() || !pending_keys_.empty(); });
    // A scene change brings its new pipelines in a burst: gather them before touching the disk.
    if (!stop_) wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stop_; });
    WritePending(lock);
    if (stop_) return;
  }
}

}  // namespace renderer::exec
