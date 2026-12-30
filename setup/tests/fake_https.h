// Made-up HTTPS servers for the game's version check (fm4setup/launch_check.h): each behaves badly in one way. No
// network. For the unit tests, and for the development build of the game, which plays the same cases while it runs.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "fm4setup/https_download.h"

namespace fm4setup::fake_https {

// GitHub's /releases/latest reply, cut down.
inline std::string ReleaseJson(const std::string& tag, bool draft = false, bool prerelease = false) {
  return "{\"html_url\":\"https://github.com/fm4ever/fm4ever/releases/tag/" + tag + "\",\"tag_name\":\"" + tag +
         "\",\"draft\":" + (draft ? "true" : "false") + ",\"prerelease\":" + (prerelease ? "true" : "false") + ",\"assets\":[]}";
}

// The cases by name:
//   answer:<tag>  a good reply, that release the newest
//   status:<n>    HTTP <n> (403, 429: rate limited)
//   portal        a sign-in page instead of the reply
//   redirect      a redirect to another host
//   garbage       bytes that aren't JSON
//   huge          a reply that never ends
//   silent        connected, then nothing at all
//   drip          a reply of one byte a second
//   cut           the connection closes in the middle of the reply
//   lost          the network goes away in the middle of the reply
//   tls           the secure connection fails
//   offline       the name can't be looked up
//   stuck         a name lookup that hangs and can't be interrupted
//   broken        an error thrown in the middle
class Server final : public DownloadTransport {
 public:
  explicit Server(std::string name) : name_(std::move(name)) {
    if (name_.rfind("answer:", 0) == 0) body_ = ReleaseJson(name_.substr(7));
    if (name_ == "portal") body_ = "<html><body>Welcome to the hotel. Sign in to go online.</body></html>";
    if (name_ == "garbage") body_ = std::string("\x00\xff\xfe{]\"\\u12", 11) + std::string(5000, '[');
    if (name_ == "drip" || name_ == "cut" || name_ == "lost") body_ = ReleaseJson("v99.0.0");
  }

  DownloadStatus Open(const HttpsAddress&, const ByteRange*, int stall_ms, const std::atomic<bool>* cancel, TransportReply& reply,
                      std::string& why) override {
    at_ = 0;
    reply.status = 200;
    if (name_.rfind("status:", 0) == 0) reply.status = std::atoi(name_.c_str() + 7);
    if (name_ == "redirect") {
      reply.status = 302;
      reply.location = "https://login.example.com/";
    }
    if (name_ == "silent") return Nothing(stall_ms, cancel, why);
    if (name_ == "tls") return End("the secure connection failed: unknown issuer", DownloadStatus::kCertificate, why);
    if (name_ == "offline") return End("the name could not be resolved", DownloadStatus::kOffline, why);
    if (name_ == "stuck") {
      std::this_thread::sleep_for(std::chrono::minutes(10));
      return End("back after ten minutes", DownloadStatus::kOffline, why);
    }
    return DownloadStatus::kOk;
  }

  DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int stall_ms, const std::atomic<bool>* cancel, std::string& why) override {
    got = 0;
    if (name_ == "broken") throw 42;
    if (name_ == "huge") {
      std::memset(buffer, ' ', capacity);
      got = capacity;
      return DownloadStatus::kOk;
    }
    size_t most = capacity;
    if (name_ == "drip") {
      const DownloadStatus s = Nothing(1000, cancel, why);
      if (s == DownloadStatus::kCancelled) return s;
      most = 1;
    }
    if ((name_ == "cut" || name_ == "lost") && at_ >= body_.size() / 2) {
      if (name_ == "lost") return Nothing(stall_ms, cancel, why);
      return End("the connection was reset", DownloadStatus::kNetwork, why);
    }
    got = std::min({most, body_.size() - at_, name_ == "cut" || name_ == "lost" ? body_.size() / 2 : body_.size()});
    std::memcpy(buffer, body_.data() + at_, got);
    at_ += got;
    return DownloadStatus::kOk;
  }

  void Close() override {}

 private:
  static DownloadStatus End(const char* text, DownloadStatus status, std::string& why) {
    why = text;
    return status;
  }
  // As the real transports wait: until the stall time, or a moment after *cancel.
  static DownloadStatus Nothing(int stall_ms, const std::atomic<bool>* cancel, std::string& why) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(stall_ms);
    while (std::chrono::steady_clock::now() < until) {
      if (cancel && *cancel) return End("cancelled", DownloadStatus::kCancelled, why);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return End("stalled", DownloadStatus::kNetwork, why);
  }

  const std::string name_;
  std::string body_;
  size_t at_ = 0;
};

}  // namespace fm4setup::fake_https