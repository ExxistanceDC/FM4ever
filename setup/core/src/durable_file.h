// FM4ever Setup: a file written for an update (inside the core only; release_update.cpp, https_download.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>

#include "fm4setup/install_layout.h"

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
#include <unistd.h>
#endif

namespace fm4setup {

// A file written and flushed to the disk before it counts, so a power cut can't leave a renamed file without its
// contents. Closed without flushing if never Finish()ed.
class DurableFile {
 public:
  DurableFile() = default;
  DurableFile(const DurableFile&) = delete;
  DurableFile& operator=(const DurableFile&) = delete;
  ~DurableFile() {
#ifdef _WIN32
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#else
    if (fd_ >= 0) close(fd_);
#endif
  }
  bool Open(const std::filesystem::path& path) {
    const std::filesystem::path p = LongPath(path);
#ifdef _WIN32
    handle_ = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return handle_ != INVALID_HANDLE_VALUE;
#else
    fd_ = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    return fd_ >= 0;
#endif
  }
  bool Write(const void* data, size_t size) {
    const char* at = static_cast<const char*>(data);
    while (size) {
#ifdef _WIN32
      const DWORD part = DWORD(std::min<size_t>(size, 1u << 30));
      DWORD wrote = 0;
      if (!WriteFile(handle_, at, part, &wrote, nullptr) || wrote == 0) return false;
#else
      const ssize_t wrote = write(fd_, at, size);
      if (wrote <= 0) return false;
#endif
      at += wrote;
      size -= size_t(wrote);
    }
    return true;
  }
  bool Finish() {
#ifdef _WIN32
    const bool ok = FlushFileBuffers(handle_) != 0;
    const bool closed = CloseHandle(handle_) != 0;
    handle_ = INVALID_HANDLE_VALUE;
    return ok && closed;
#else
    const bool ok = fsync(fd_) == 0;
    const bool closed = close(fd_) == 0;
    fd_ = -1;
    return ok && closed;
#endif
  }

 private:
#ifdef _WIN32
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
};

}  // namespace fm4setup
