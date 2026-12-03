#include "exec/pipeline_guard.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include <xxhash.h>

#include "exec/path_text.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace renderer::exec {

namespace {

constexpr char kMagic[8] = {'F', 'M', '4', 'P', 'I', 'N', 'F', '\0'};

template <typename T>
void Put(std::vector<uint8_t>& out, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

uint64_t Check(const PipelineKey& key) { return XXH3_64bits(&key, sizeof(key)); }

// The thread's last slot: its next claim tries there first (a worker keeps one slot).
thread_local uint32_t t_slot_hint = UINT32_MAX;

}  // namespace

PipelineGuard::~PipelineGuard() {
#ifdef _WIN32
  if (view_) UnmapViewOfFile(view_);
  if (mapping_) CloseHandle(mapping_);
  if (file_) CloseHandle(file_);
#else
  if (view_) munmap(view_, kFileSize);
  if (fd_ >= 0) close(fd_);
#endif
}

std::vector<uint8_t> PipelineGuard::Header() const {
  std::vector<uint8_t> header(kMagic, kMagic + 8);
  Put(header, kFormat);
  Put(header, kSlots);
  Put(header, uint32_t(sizeof(Slot)));
  Put(header, uint32_t(sizeof(PipelineKey)));
  Put(header, stamp_.modification_version);
  Put(header, stamp_.derivation_version);
  return header;
}

bool PipelineGuard::Map(const std::filesystem::path& path, std::vector<uint8_t>& before) {
  before.clear();
#ifdef _WIN32
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size = {};
  if (GetFileSizeEx(file, &size) && size.QuadPart == LONGLONG(kFileSize)) {
    before.resize(kFileSize);
    DWORD read = 0;
    if (!ReadFile(file, before.data(), DWORD(kFileSize), &read, nullptr) || read != kFileSize) {
      before.clear();
    }
  }
  HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, DWORD(kFileSize), nullptr);
  void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, kFileSize) : nullptr;
  if (!view) {
    if (mapping) CloseHandle(mapping);
    CloseHandle(file);
    return false;
  }
  file_ = file;
  mapping_ = mapping;
  view_ = static_cast<uint8_t*>(view);
#else
  const int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
  if (fd < 0) return false;
  const off_t size = lseek(fd, 0, SEEK_END);
  if (size == off_t(kFileSize)) {
    before.resize(kFileSize);
    if (pread(fd, before.data(), kFileSize, 0) != ssize_t(kFileSize)) before.clear();
  }
  void* view = MAP_FAILED;
  if (ftruncate(fd, off_t(kFileSize)) == 0) {
    view = mmap(nullptr, kFileSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  }
  if (view == MAP_FAILED) {
    close(fd);
    return false;
  }
  fd_ = fd;
  view_ = static_cast<uint8_t*>(view);
#endif
  return true;
}

bool PipelineGuard::Open(const std::filesystem::path& directory, PipelineStore::KeyStamp stamp) {
  directory_ = directory;
  stamp_ = stamp;
  std::error_code error;
  std::filesystem::create_directories(directory, error);

  // The list so far (another stamp: none - the translator changed, so may the crash).
  std::vector<PipelineKey> listed;
  std::string list_report;
  const std::filesystem::path list_path = directory / kCrashFile;
  if (std::filesystem::exists(list_path, error)) {
    if (!PipelineStore::ReadKeyFile(list_path, stamp, listed, list_report)) listed.clear();
  }
  for (const PipelineKey& key : listed) {
    if (crashed_.insert(key).second) crashed_order_.push_back(key);
  }

  std::vector<uint8_t> before;
  const bool mapped = Map(directory / kInFlightFile, before);
  const std::vector<uint8_t> header = Header();
  if (before.size() == kFileSize && std::memcmp(before.data(), header.data(), header.size()) == 0) {
    for (uint32_t i = 0; i < kSlots; ++i) {
      Slot slot;
      std::memcpy(&slot, before.data() + kHeaderSize + size_t(i) * sizeof(Slot), sizeof(Slot));
      if (slot.state != kInFlight || slot.check != Check(slot.key)) continue;
      found_.push_back(slot.key);
      if (crashed_.insert(slot.key).second) crashed_order_.push_back(slot.key);
    }
  }
  if (mapped) {
    std::memset(view_, 0, kFileSize);
    std::memcpy(view_, header.data(), header.size());
  }
  if (!found_.empty()) WriteCrashList();

  open_report_ = std::to_string(crashed_.size()) + " pipelines on the crash list";
  if (!found_.empty()) {
    open_report_ += " (" + std::to_string(found_.size()) +
                    " whose build the last run started and never finished)";
  }
  if (!mapped) open_report_ += "; builds not guarded (cannot map " + std::string(kInFlightFile) + ")";
  return mapped;
}

void PipelineGuard::WriteCrashList() {
  const std::filesystem::path path = directory_ / kCrashFile;
  std::error_code error;
  if (crashed_order_.empty()) {
    std::filesystem::remove(path, error);
    return;
  }
  std::vector<uint8_t> bytes = PipelineStore::KeyFileHeader(stamp_);
  for (const PipelineKey& key : crashed_order_) {
    Put(bytes, key);
    Put(bytes, uint64_t(Check(key)));
  }
  std::filesystem::path temporary = path;
  temporary += ".new";
  if (std::FILE* file = OpenPathFile(temporary, "wb")) {
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    const bool closed = std::fclose(file) == 0;
    if (written && closed) {
      std::filesystem::rename(temporary, path, error);
      if (!error) return;
    }
  }
  std::filesystem::remove(temporary, error);
}

bool PipelineGuard::Cleared(const PipelineKey& key) {
  if (!crashed_.erase(key)) return false;
  for (auto it = crashed_order_.begin(); it != crashed_order_.end(); ++it) {
    if (*it == key) {
      crashed_order_.erase(it);
      break;
    }
  }
  WriteCrashList();
  return true;
}

int PipelineGuard::Begin(const PipelineKey& key, bool precompile) {
  if (!view_) return -1;
  Slot* all = slots();
  const uint32_t start = t_slot_hint < kSlots ? t_slot_hint : 0;
  for (uint32_t n = 0; n < kSlots; ++n) {
    const uint32_t i = (start + n) % kSlots;
    std::atomic_ref<uint32_t> state(all[i].state);
    uint32_t expected = kFree;
    if (state.load(std::memory_order_relaxed) != kFree ||
        !state.compare_exchange_strong(expected, kWriting, std::memory_order_acquire)) {
      continue;
    }
    all[i].origin = precompile ? 1 : 0;
    std::memcpy(&all[i].key, &key, sizeof(key));
    all[i].check = Check(key);
    state.store(kInFlight, std::memory_order_release);
    t_slot_hint = i;
    return int(i);
  }
  return -1;
}

void PipelineGuard::End(int slot) {
  if (!view_ || slot < 0 || uint32_t(slot) >= kSlots) return;
  std::atomic_ref<uint32_t>(slots()[slot].state).store(kFree, std::memory_order_release);
}

}  // namespace renderer::exec
