// FM4ever Setup: HTTPS GET through the system's libcurl (curl_https.h).
#include "fm4setup/curl_https.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <string_view>
#include <thread>
#include <type_traits>

#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace fm4setup {

namespace {

struct Body {
  std::string* out;
  size_t max;
  bool too_large = false;
};

// CURLOPT_WRITEFUNCTION: appends, or stops the transfer (a short count) past the limit.
size_t Write(char* data, size_t size, size_t count, void* user) {
  Body* body = static_cast<Body*>(user);
  const size_t n = size * count;
  if (body->out->size() + n > body->max) {
    body->too_large = true;
    return 0;
  }
  body->out->append(data, n);
  return n;
}

using WriteFunction = size_t (*)(char*, size_t, size_t, void*);

}  // namespace

HttpsReply CurlHttpsGet(const CurlApi& api, const std::string& url, const std::string& user_agent,
                        const std::string& accept, int timeout_ms, size_t max_body) {
  HttpsReply r;
  if (url.rfind("https://", 0) != 0) {
    r.error = "not an https address";
    return r;
  }
  if (!api.complete()) {
    r.error = "HTTPS is not available on this system (no libcurl)";
    return r;
  }
  void* curl = api.easy_init();
  if (!curl) {
    r.error = "starting libcurl";
    return r;
  }
  void* headers = nullptr;
  if (!accept.empty()) headers = api.slist_append(nullptr, ("Accept: " + accept).c_str());
  char error[curl::kErrorSize] = {};
  Body body{&r.body, max_body};
  const long step = std::max(1, timeout_ms);
  const long stall_seconds = std::max(1L, (step + 999) / 1000);
  int code = curl::kOk;
  const auto set = [&](int option, auto value) {
    if (code == curl::kOk) code = api.easy_setopt(curl, option, value);
  };
  set(curl::kOptErrorBuffer, static_cast<char*>(error));
  set(curl::kOptUrl, url.c_str());
  // https only, redirects too: the names where libcurl has them (7.85 and later), else the bit masks.
  if (code == curl::kOk) {
    code = api.easy_setopt(curl, curl::kOptProtocolsStr, "https");
    if (code == curl::kUnknownOption) code = api.easy_setopt(curl, curl::kOptProtocols, curl::kProtoHttps);
  }
  if (code == curl::kOk) {
    code = api.easy_setopt(curl, curl::kOptRedirProtocolsStr, "https");
    if (code == curl::kUnknownOption) code = api.easy_setopt(curl, curl::kOptRedirProtocols, curl::kProtoHttps);
  }
  set(curl::kOptFollowLocation, 1L);
  set(curl::kOptMaxRedirs, 5L);
  set(curl::kOptNoSignal, 1L);  // no SIGALRM from the name lookup's timeout (setup has threads)
  set(curl::kOptConnectTimeoutMs, step);
  set(curl::kOptLowSpeedLimit, 1L);
  set(curl::kOptLowSpeedTime, stall_seconds);
  set(curl::kOptTimeoutMs, 4 * step);
  if (!user_agent.empty()) set(curl::kOptUserAgent, user_agent.c_str());
  if (headers) set(curl::kOptHttpHeader, headers);
  set(curl::kOptWriteFunction, static_cast<WriteFunction>(&Write));
  set(curl::kOptWriteData, static_cast<void*>(&body));
  if (code != curl::kOk) {
    r.error = std::string("setting up the request: ") + api.easy_strerror(code);
  } else {
    code = api.easy_perform(curl);
    if (body.too_large) {
      r.body.clear();
      r.error = "the reply is larger than " + std::to_string(max_body) + " bytes";
    } else if (code != curl::kOk) {
      r.body.clear();
      r.error = error[0] ? std::string(error) : std::string(api.easy_strerror(code));
    } else {
      long status = 0;
      if (api.easy_getinfo(curl, curl::kInfoResponseCode, &status) != curl::kOk) {
        r.error = "reading the reply's status";
      } else {
        r.status = int(status);
        r.ok = true;
      }
    }
  }
  if (headers) api.slist_free_all(headers);
  api.easy_cleanup(curl);
  if (!r.ok) r.status = 0;
  return r;
}

// --- The download's transport -------------------------------------------------------------------------

namespace {

using HeaderFunction = size_t (*)(char*, size_t, size_t, void*);

// What a stopped transfer's CURLcode means to the download.
DownloadStatus CurlStatus(int code) {
  switch (code) {
    case curl::kCouldntResolveProxy:
    case curl::kCouldntResolveHost:
    case curl::kCouldntConnect:
      return DownloadStatus::kOffline;
    case curl::kPeerFailedVerification:
    case curl::kSslCertProblemOld:
    case curl::kSslCacertBadFile:
    case curl::kSslIssuerError:
    case curl::kSslInvalidCertStatus:
      return DownloadStatus::kCertificate;
    default:
      return DownloadStatus::kNetwork;
  }
}

// A header line's value after "name:", trimmed; false when the line is another header.
bool HeaderValue(std::string_view line, std::string_view name, std::string& out) {
  if (line.size() <= name.size() || line[name.size()] != ':') return false;
  for (size_t i = 0; i < name.size(); ++i) {
    const char a = char(std::tolower(static_cast<unsigned char>(line[i]))), b = name[i];
    if (a != b) return false;
  }
  std::string_view v = line.substr(name.size() + 1);
  while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
  while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
  out.assign(v);
  return true;
}

class CurlTransport final : public DownloadTransport {
 public:
  CurlTransport(const CurlApi& api, std::string user_agent) : api_(api), user_agent_(std::move(user_agent)) {}
  ~CurlTransport() override {
    CurlTransport::Close();
    if (multi_) api_.multi_cleanup(multi_);
  }

  DownloadStatus Open(const HttpsAddress& to, const ByteRange* range, int stall_ms, const std::atomic<bool>* cancel, TransportReply& reply,
                      std::string& why) override {
    Close();
    if (!multi_) multi_ = api_.multi_init();
    if (!multi_) return Fail("starting libcurl", DownloadStatus::kNetwork, why);
    easy_ = api_.easy_init();
    if (!easy_) return Fail("starting libcurl", DownloadStatus::kNetwork, why);
    // The address goes as it was checked (GitHub's file addresses are signed): nothing re-escapes or squashes it.
    url_ = "https://" + to.host + (to.port == 443 ? std::string() : ":" + std::to_string(to.port)) + to.target;
    headers_ = api_.slist_append(nullptr, "Accept-Encoding: identity");
    if (headers_) headers_ = api_.slist_append(headers_, "Expect:");
    int code = curl::kOk;
    const auto set = [&](int option, auto value) {
      if (code == curl::kOk) code = api_.easy_setopt(easy_, option, value);
    };
    error_[0] = '\0';
    set(curl::kOptErrorBuffer, static_cast<char*>(error_));
    set(curl::kOptUrl, url_.c_str());
    if (code == curl::kOk) {
      code = api_.easy_setopt(easy_, curl::kOptProtocolsStr, "https");
      if (code == curl::kUnknownOption) code = api_.easy_setopt(easy_, curl::kOptProtocols, curl::kProtoHttps);
    }
    if (code == curl::kOk) {
      code = api_.easy_setopt(easy_, curl::kOptRedirProtocolsStr, "https");
      if (code == curl::kUnknownOption) code = api_.easy_setopt(easy_, curl::kOptRedirProtocols, curl::kProtoHttps);
    }
    set(curl::kOptFollowLocation, 0L);  // each redirect is looked at by HttpsDownload before it is followed
    set(curl::kOptPathAsIs, 1L);
    set(curl::kOptNoSignal, 1L);  // no SIGALRM from the name lookup's timeout (setup has threads)
    set(curl::kOptConnectTimeoutMs, long(std::max(1, stall_ms)));
    set(curl::kOptUserAgent, user_agent_.c_str());
    if (headers_) set(curl::kOptHttpHeader, headers_);
    if (range) {
      range_ = std::to_string(range->first) + "-" + std::to_string(range->last);
      set(curl::kOptRange, range_.c_str());
    }
    set(curl::kOptHeaderFunction, static_cast<HeaderFunction>(&OnHeader));
    set(curl::kOptHeaderData, static_cast<void*>(this));
    set(curl::kOptWriteFunction, static_cast<HeaderFunction>(&OnBody));
    set(curl::kOptWriteData, static_cast<void*>(this));
    if (code != curl::kOk) return Fail((std::string("setting up the request: ") + api_.easy_strerror(code)).c_str(), DownloadStatus::kNetwork, why);
    if (api_.multi_add_handle(multi_, easy_) != 0) return Fail("starting the request", DownloadStatus::kNetwork, why);
    added_ = true;
    last_ = std::chrono::steady_clock::now();
    while (!headers_done_) {
      if (done_) return Ended("receiving the reply", why);
      const DownloadStatus s = Pump("receiving the reply", stall_ms, cancel, why);
      if (s != DownloadStatus::kOk) return s;
    }
    reply.status = status_;
    reply.location = location_;
    reply.content_length = content_length_;
    reply.content_range = content_range_;
    reply.etag = etag_;
    return DownloadStatus::kOk;
  }

  DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int stall_ms, const std::atomic<bool>* cancel, std::string& why) override {
    got = 0;
    if (!easy_) return Fail("reading the reply", DownloadStatus::kNetwork, why);
    last_ = std::chrono::steady_clock::now();
    for (;;) {
      const size_t have = body_.size() - at_;
      if (have) {
        got = std::min(capacity, have);
        std::memcpy(buffer, body_.data() + at_, got);
        at_ += got;
        if (at_ == body_.size()) {
          body_.clear();
          at_ = 0;
        }
        return DownloadStatus::kOk;
      }
      if (done_) {
        if (result_ == curl::kOk) return DownloadStatus::kOk;  // the end of the body
        return Ended("reading the reply", why);
      }
      const DownloadStatus s = Pump("reading the reply", stall_ms, cancel, why);
      if (s != DownloadStatus::kOk) return s;
    }
  }

  void Close() override {
    if (easy_) {
      if (added_) api_.multi_remove_handle(multi_, easy_);
      api_.easy_cleanup(easy_);
      easy_ = nullptr;
    }
    if (headers_) {
      api_.slist_free_all(headers_);
      headers_ = nullptr;
    }
    added_ = paused_ = headers_done_ = done_ = false;
    result_ = curl::kOk;
    status_ = 0;
    location_.clear();
    content_length_.clear();
    content_range_.clear();
    etag_.clear();
    body_.clear();
    at_ = 0;
  }

 private:
  // At most this much of the body waits for Read; curl is paused beyond it.
  static constexpr size_t kBuffered = 4u << 20;

  static size_t OnHeader(char* data, size_t size, size_t count, void* user) {
    auto* self = static_cast<CurlTransport*>(user);
    const size_t n = size * count;
    const std::string_view line(data, n);
    self->last_ = std::chrono::steady_clock::now();
    if (line.rfind("HTTP/", 0) == 0) {
      // A status line: a new reply's headers (an interim 1xx one's come first).
      self->status_ = 0;
      self->location_.clear();
      self->content_length_.clear();
      self->content_range_.clear();
      self->etag_.clear();
      const size_t space = line.find(' ');
      for (size_t i = space == std::string_view::npos ? line.size() : space + 1; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i) {
        self->status_ = self->status_ * 10 + (line[i] - '0');
      }
    } else if (line == "\r\n" || line == "\n") {
      if (self->status_ >= 200) self->headers_done_ = true;
    } else {
      std::string v;
      if (HeaderValue(line, "location", v)) self->location_ = v;
      else if (HeaderValue(line, "content-length", v)) self->content_length_ = v;
      else if (HeaderValue(line, "content-range", v)) self->content_range_ = v;
      else if (HeaderValue(line, "etag", v)) self->etag_ = v;
    }
    return n;
  }

  static size_t OnBody(char* data, size_t size, size_t count, void* user) {
    auto* self = static_cast<CurlTransport*>(user);
    const size_t n = size * count;
    if (self->body_.size() - self->at_ >= kBuffered) {
      self->paused_ = true;
      return curl::kWritePause;  // curl keeps these bytes and gives them again once unpaused
    }
    self->headers_done_ = true;  // a body means the headers are complete
    self->last_ = std::chrono::steady_clock::now();
    if (self->at_ && self->at_ >= self->body_.size() / 2) {
      self->body_.erase(0, self->at_);
      self->at_ = 0;
    }
    self->body_.append(data, n);
    return n;
  }

  // One turn of the transfer: curl works, then waits up to 25 ms for the network. kOk when nothing went wrong.
  DownloadStatus Pump(const char* step, int stall_ms, const std::atomic<bool>* cancel, std::string& why) {
    if (cancel && cancel->load()) {
      why = "cancelled";
      return DownloadStatus::kCancelled;
    }
    if (paused_ && body_.size() - at_ < kBuffered / 2) {
      paused_ = false;
      api_.easy_pause(easy_, curl::kPauseContinue);  // may hand over the bytes it kept, here and now
    }
    int running = 0;
    const int mc = api_.multi_perform(multi_, &running);
    if (mc != 0 && mc != -1) return Fail(step, DownloadStatus::kNetwork, why);  // -1: "call again", libcurl before 7.20
    int left = 0;
    while (void* m = api_.multi_info_read(multi_, &left)) {
      const auto* msg = static_cast<const CurlMessage*>(m);
      if (msg->msg == curl::kMsgDone && msg->easy_handle == easy_) {
        done_ = true;
        result_ = msg->data.result;
      }
    }
    if (done_ || headers_done_ || body_.size() > at_) return DownloadStatus::kOk;
    if (std::chrono::steady_clock::now() - last_ >= std::chrono::milliseconds(stall_ms)) {
      why = std::string(step) + " stalled: nothing for " + std::to_string(stall_ms) + " ms";
      return DownloadStatus::kNetwork;
    }
    int fds = 0;
    const auto wait = api_.multi_poll ? api_.multi_poll : api_.multi_wait;
    const auto before = std::chrono::steady_clock::now();
    wait(multi_, nullptr, 0, 25, &fds);
    // multi_wait returns at once when curl has nothing to wait on (before 7.66 and multi_poll): no busy loop.
    if (std::chrono::steady_clock::now() - before < std::chrono::milliseconds(1)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return DownloadStatus::kOk;
  }

  DownloadStatus Ended(const char* step, std::string& why) {
    why = std::string(step) + ": " + (error_[0] ? std::string(error_) : std::string(api_.easy_strerror(result_)));
    return result_ == curl::kOk ? DownloadStatus::kNetwork : CurlStatus(result_);
  }

  static DownloadStatus Fail(const char* step, DownloadStatus s, std::string& why) {
    why = step;
    return s;
  }

  const CurlApi& api_;
  const std::string user_agent_;
  void* multi_ = nullptr;
  void* easy_ = nullptr;
  void* headers_ = nullptr;
  bool added_ = false, paused_ = false, headers_done_ = false, done_ = false;
  int result_ = curl::kOk;
  int status_ = 0;
  std::string url_, range_, location_, content_length_, content_range_, etag_;
  std::string body_;
  size_t at_ = 0;
  char error_[curl::kErrorSize] = {};
  std::chrono::steady_clock::time_point last_;
};

}  // namespace

std::unique_ptr<DownloadTransport> MakeCurlTransport(const CurlApi& api, const std::string& user_agent) {
  if (!api.can_download()) return nullptr;
  return std::make_unique<CurlTransport>(api, user_agent);
}

#ifndef _WIN32

const CurlApi* LoadSystemCurl() {
  // Once (a function-local static: thread-safe), kept for the run; the library is never unloaded.
  static const CurlApi* const loaded = []() -> const CurlApi* {
    void* lib = nullptr;
    for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4"}) {
      lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
      if (lib) break;
    }
    if (!lib) return nullptr;
    static CurlApi api;
    const auto get = [&](auto& fn, const char* symbol) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, symbol));
    };
    get(api.global_init, "curl_global_init");
    get(api.easy_init, "curl_easy_init");
    get(api.easy_setopt, "curl_easy_setopt");
    get(api.easy_perform, "curl_easy_perform");
    get(api.easy_getinfo, "curl_easy_getinfo");
    get(api.easy_cleanup, "curl_easy_cleanup");
    get(api.easy_strerror, "curl_easy_strerror");
    get(api.slist_append, "curl_slist_append");
    get(api.slist_free_all, "curl_slist_free_all");
    // The download's; a libcurl without them still serves the check.
    get(api.easy_pause, "curl_easy_pause");
    get(api.multi_init, "curl_multi_init");
    get(api.multi_add_handle, "curl_multi_add_handle");
    get(api.multi_remove_handle, "curl_multi_remove_handle");
    get(api.multi_perform, "curl_multi_perform");
    get(api.multi_wait, "curl_multi_wait");
    get(api.multi_poll, "curl_multi_poll");
    get(api.multi_info_read, "curl_multi_info_read");
    get(api.multi_cleanup, "curl_multi_cleanup");
    if (!api.complete() || api.global_init(curl::kGlobalDefault) != curl::kOk) return nullptr;
    return &api;
  }();
  return loaded;
}

#else

const CurlApi* LoadSystemCurl() { return nullptr; }

#endif

}  // namespace fm4setup
