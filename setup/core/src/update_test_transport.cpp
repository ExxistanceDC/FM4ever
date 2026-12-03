// FM4ever Setup: the test build's way of getting a release, compiled in only by the CMake option
// FM4EVER_SETUP_UPDATE_TEST, which also gives it a test key, a test repository and a test version. A real setup has none
// of this: the file isn't in its sources, and the release scripts refuse an exe holding the marker.
// The folder is fixed when the build is configured (FM4EVER_UPDATE_TEST_SERVE); nothing at run time names another.
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <thread>

#include "fm4setup/install_layout.h"
#include "fm4setup/update_flow.h"

#if !defined(FM4EVER_UPDATE_TEST) || !FM4EVER_UPDATE_TEST || !defined(FM4EVER_UPDATE_TEST_SERVE)
#error only the test build compiles this file
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

const fs::path& ServeFolder() {
  static const fs::path folder = PathFromUtf8(FM4EVER_UPDATE_TEST_SERVE);
  return folder;
}

// <folder>\slow_ms.txt: a pause per 64 KB, so a test can kill a download part-way.
int SlowMs() {
  std::ifstream f(ServeFolder() / "slow_ms.txt");
  int ms = 0;
  f >> ms;
  return std::clamp(ms, 0, 1000);
}

// <folder>\no_range.txt: the server ignores byte ranges and sends the whole file, as some do ('s fallback).
bool NoRange() {
  std::error_code ec;
  return fs::exists(ServeFolder() / "no_range.txt", ec);
}

// Answers any address from the folder, by the last part of its path. Byte ranges as GitHub's file host answers them: a
// 206 with Content-Range and an ETag.
class FolderTransport final : public DownloadTransport {
 public:
  DownloadStatus Open(const HttpsAddress& to, const ByteRange* range, int, const std::atomic<bool>*, TransportReply& reply, std::string&) override {
    const fs::path file = ServeFolder() / PathFromUtf8(to.target.substr(to.target.rfind('/') + 1));
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    reply.status = ec ? 404 : 200;
    if (ec) return DownloadStatus::kOk;
    in_.close();
    in_.clear();
    in_.open(file, std::ios::binary);
    left_ = size;
    reply.etag = "\"" + std::to_string(size) + "-" + std::to_string(fs::last_write_time(file, ec).time_since_epoch().count()) + "\"";
    if (range && !NoRange()) {
      if (range->first > range->last || range->last >= size) {
        reply.status = 416;
        left_ = 0;
        return DownloadStatus::kOk;
      }
      reply.status = 206;
      reply.content_range = "bytes " + std::to_string(range->first) + "-" + std::to_string(range->last) + "/" + std::to_string(size);
      in_.seekg(std::streamoff(range->first));
      left_ = range->last - range->first + 1;
    }
    reply.content_length = std::to_string(left_);
    slow_ms_ = SlowMs();
    return DownloadStatus::kOk;
  }
  DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int, const std::atomic<bool>* cancel, std::string&) override {
    if (cancel && cancel->load()) return DownloadStatus::kCancelled;
    if (slow_ms_) std::this_thread::sleep_for(std::chrono::milliseconds(slow_ms_));
    in_.read(static_cast<char*>(buffer), std::streamsize(std::min<uint64_t>(std::min<size_t>(capacity, 64 * 1024), left_)));
    got = size_t(in_.gcount());
    left_ -= got;
    return DownloadStatus::kOk;
  }
  void Close() override { in_.close(); }

 private:
  std::ifstream in_;
  uint64_t left_ = 0;
  int slow_ms_ = 0;
};

}  // namespace

const char* UpdateTestMarker() {
  static const char kMarker[] = "FM4EVER-UPDATE-TEST-BUILD";
  return kMarker;
}

DownloadTransport* AppUpdateTransport() {
  static FolderTransport transport;
  return &transport;
}

bool UpdateTestLatestReply(std::string& json) {
  std::ifstream f(ServeFolder() / "latest.json", std::ios::binary);
  if (!f) return false;
  json.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

}  // namespace fm4setup
