// FM4ever Setup: a streaming HTTPS download to a file (see https_download.h).
#include "fm4setup/https_download.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "durable_file.h"
#include "fm4setup/curl_https.h"
#include "fm4setup/install_layout.h"
#include "winhttp_common.h"

namespace fm4setup {

namespace fs = std::filesystem;

const char* DownloadStatusName(DownloadStatus status) {
  switch (status) {
    case DownloadStatus::kOk: return "ok";
    case DownloadStatus::kCancelled: return "cancelled";
    case DownloadStatus::kOffline: return "offline";
    case DownloadStatus::kNetwork: return "network";
    case DownloadStatus::kCertificate: return "certificate";
    case DownloadStatus::kHostRefused: return "host-refused";
    case DownloadStatus::kTooManyRedirects: return "too-many-redirects";
    case DownloadStatus::kHttpStatus: return "http-status";
    case DownloadStatus::kTooLarge: return "too-large";
    case DownloadStatus::kTruncated: return "truncated";
    case DownloadStatus::kDisk: return "disk";
    case DownloadStatus::kNotAvailable: return "not-available";
    case DownloadStatus::kNoRange: return "no-range";
    case DownloadStatus::kChanged: return "changed";
  }
  return "?";
}

// --- The system's transport ------------------------------------------------------------------------------------------

namespace {

constexpr const char* kSetupAgent = "FM4ever-Setup";

#ifdef _WIN32

// WinHTTP's documented way to stop a request that is in progress is to close its handle, in asynchronous mode (it
// warns against doing so to a synchronous one, another thread's call may still be using it). So this thread only ever
// waits on the state below, with its own clock, and can walk away at any moment. The state lives until WinHTTP's last
// callback: it may write into the buffer until then.
struct AsyncRequest {
  std::mutex m;
  std::condition_variable cv;
  bool completed = false;  // the one operation in progress has ended
  DWORD error = 0;         // ... in this error
  DWORD bytes = 0;         // ... with this many bytes read
  DWORD secure_flags = 0;  // why a secure connection failed
  bool closing = false;    // the last callback has been made
  std::vector<char> buffer = std::vector<char>(256 * 1024);
};

void CALLBACK OnWinHttpStatus(HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD length) {
  auto* keep = reinterpret_cast<std::shared_ptr<AsyncRequest>*>(context);
  if (!keep) return;
  const std::shared_ptr<AsyncRequest> r = *keep;
  std::lock_guard<std::mutex> lock(r->m);
  switch (status) {
    case WINHTTP_CALLBACK_STATUS_SECURE_FAILURE:
      if (info) r->secure_flags = *static_cast<const DWORD*>(info);
      return;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
      r->completed = true;
      break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
      r->bytes = length;
      r->completed = true;
      break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
      r->error = static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError;
      r->completed = true;
      break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
      r->closing = true;
      delete keep;
      break;
    default:
      return;
  }
  r->cv.notify_all();
}

std::string SecureFailureWords(DWORD flags) {
  std::string s;
  const auto add = [&](DWORD bit, const char* word) {
    if (flags & bit) s += std::string(s.empty() ? "" : ", ") + word;
  };
  add(WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID, "expired");
  add(WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA, "unknown issuer");
  add(WINHTTP_CALLBACK_STATUS_FLAG_CERT_CN_INVALID, "wrong name");
  add(WINHTTP_CALLBACK_STATUS_FLAG_CERT_REVOKED, "revoked");
  add(WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CERT, "invalid");
  add(WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR, "channel error");
  return s;
}

class WinHttpTransport final : public DownloadTransport {
 public:
  explicit WinHttpTransport(std::string user_agent) : user_agent_(std::move(user_agent)) {}
  ~WinHttpTransport() override {
    WinHttpTransport::Close();
    if (session_) WinHttpCloseHandle(session_);
  }

  DownloadStatus Open(const HttpsAddress& to, const ByteRange* range, int stall_ms, const std::atomic<bool>* cancel, TransportReply& reply,
                      std::string& why) override {
    Close();
    if (!session_) session_ = OpenWinHttpSession(user_agent_, WINHTTP_FLAG_ASYNC);
    if (!session_) return Failed("starting WinHTTP", GetLastError(), why);
    WinHttpSetTimeouts(session_, stall_ms, stall_ms, stall_ms, stall_ms);
    connect_ = WinHttpConnect(session_, WinHttpWide(to.host).c_str(), INTERNET_PORT(to.port), 0);
    if (!connect_) return Failed("connecting", GetLastError(), why);
    // The address goes as it was checked: nothing re-escapes it (GitHub's file addresses are signed), and it can hold
    // nothing that needs escaping.
    request_ = WinHttpOpenRequest(connect_, L"GET", WinHttpWide(to.target).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);
    if (!request_) return Failed("opening the request", GetLastError(), why);
    KeepRequestAnonymous(request_);
    // Each redirect is looked at before it is followed; a request that would follow them isn't sent.
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request_, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never))) return Failed("setting the redirect policy", GetLastError(), why);
    state_ = std::make_shared<AsyncRequest>();
    auto* keep = new std::shared_ptr<AsyncRequest>(state_);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(keep);
    if (!WinHttpSetOption(request_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        WinHttpSetStatusCallback(request_, OnWinHttpStatus, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      const DWORD err = GetLastError();
      delete keep;
      state_.reset();
      return Failed("setting up the request", err, why);
    }
    // From here the last callback frees keep.
    std::wstring headers = L"Accept-Encoding: identity";
    if (range) headers += WinHttpWide("\r\nRange: bytes=" + std::to_string(range->first) + "-" + std::to_string(range->last));
    if (!WinHttpSendRequest(request_, headers.c_str(), DWORD(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, context)) {
      return Failed("sending the request", GetLastError(), why);
    }
    DownloadStatus s = Wait("sending the request", stall_ms, cancel, why);
    if (s != DownloadStatus::kOk) return s;
    if (!WinHttpReceiveResponse(request_, nullptr)) return Failed("receiving the reply", GetLastError(), why);
    s = Wait("receiving the reply", stall_ms, cancel, why);
    if (s != DownloadStatus::kOk) return s;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                             WINHTTP_NO_HEADER_INDEX)) {
      return Failed("reading the reply's status", GetLastError(), why);
    }
    reply.status = int(status);
    reply.location = Header(WINHTTP_QUERY_LOCATION);
    reply.content_length = Header(WINHTTP_QUERY_CONTENT_LENGTH);
    reply.content_range = Header(WINHTTP_QUERY_CONTENT_RANGE);
    reply.etag = Header(WINHTTP_QUERY_ETAG);
    return DownloadStatus::kOk;
  }

  DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int stall_ms, const std::atomic<bool>* cancel, std::string& why) override {
    got = 0;
    const DWORD want = DWORD(std::min(capacity, state_->buffer.size()));
    if (!WinHttpReadData(request_, state_->buffer.data(), want, nullptr)) return Failed("reading the reply", GetLastError(), why);
    const DownloadStatus s = Wait("reading the reply", stall_ms, cancel, why);
    if (s != DownloadStatus::kOk) return s;
    got = state_->bytes;
    if (got) std::memcpy(buffer, state_->buffer.data(), got);
    return DownloadStatus::kOk;
  }

  void Close() override {
    if (request_) {
      WinHttpCloseHandle(request_);
      request_ = nullptr;
    }
    if (state_) {
      // The last callback normally comes at once. If it doesn't (a name lookup that can't be interrupted), this goes
      // on without it: the state stays alive for it.
      std::unique_lock<std::mutex> lock(state_->m);
      state_->cv.wait_for(lock, std::chrono::milliseconds(300), [&] { return state_->closing; });
      lock.unlock();
      state_.reset();
    }
    if (connect_) {
      WinHttpCloseHandle(connect_);
      connect_ = nullptr;
    }
  }

 private:
  DownloadStatus Failed(const char* step, DWORD code, std::string& why) {
    why = WinHttpError(step, code);
    switch (code) {
      case ERROR_WINHTTP_NAME_NOT_RESOLVED:
      case ERROR_WINHTTP_CANNOT_CONNECT:
        return DownloadStatus::kOffline;
      case ERROR_WINHTTP_SECURE_FAILURE: {
        if (state_) {
          std::lock_guard<std::mutex> lock(state_->m);
          const std::string words = SecureFailureWords(state_->secure_flags);
          if (!words.empty()) why += ": " + words;
        }
        return DownloadStatus::kCertificate;
      }
      default:
        return DownloadStatus::kNetwork;
    }
  }

  // The operation just started: its end, the cancel, or nothing for stall_ms (WinHTTP's own timeouts don't cover every
  // stage, a proxy's discovery for one).
  DownloadStatus Wait(const char* step, int stall_ms, const std::atomic<bool>* cancel, std::string& why) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(stall_ms);
    DWORD error = 0;
    {
      std::unique_lock<std::mutex> lock(state_->m);
      while (!state_->completed) {
        if (cancel && cancel->load()) {
          why = "cancelled";
          return DownloadStatus::kCancelled;
        }
        if (std::chrono::steady_clock::now() >= until) {
          why = std::string(step) + " stalled: nothing for " + std::to_string(stall_ms) + " ms";
          return DownloadStatus::kNetwork;
        }
        state_->cv.wait_for(lock, std::chrono::milliseconds(25));
      }
      state_->completed = false;
      error = state_->error;
      state_->error = 0;
    }
    return error ? Failed(step, error, why) : DownloadStatus::kOk;
  }

  std::string Header(DWORD which) {
    DWORD size = 0;
    WinHttpQueryHeaders(request_, which, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size < sizeof(wchar_t)) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request_, which, WINHTTP_HEADER_NAME_BY_INDEX, value.data(), &size, WINHTTP_NO_HEADER_INDEX)) return {};
    value.resize(size / sizeof(wchar_t));
    const int n = WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), out.data(), n, nullptr, nullptr);
    return out;
  }

  const std::string user_agent_;
  HINTERNET session_ = nullptr;
  HINTERNET connect_ = nullptr;
  HINTERNET request_ = nullptr;
  std::shared_ptr<AsyncRequest> state_;
};

std::unique_ptr<DownloadTransport> MakeSystemTransport(const std::string& user_agent = kSetupAgent) {
  return std::make_unique<WinHttpTransport>(user_agent);
}

#else

// Linux: the system's libcurl, loaded at run time (curl_https.h), when it has the download's functions.
// macOS: none yet, as HttpsGet.
std::unique_ptr<DownloadTransport> MakeSystemTransport(const std::string& user_agent = kSetupAgent) {
  const CurlApi* api = LoadSystemCurl();
  return api ? MakeCurlTransport(*api, user_agent) : nullptr;
}

#endif

// --- The download ----------------------------------------------------------------------------------------------------

bool Cancelled(const DownloadRequest& q) { return q.cancel && q.cancel->load(); }

bool Faulted(const DownloadRequest& q, std::string_view point) { return q.fault && q.fault(point, PathToUtf8(q.dest.filename())); }

bool IsRedirect(int status) { return status == 301 || status == 302 || status == 303 || status == 307 || status == 308; }

// Digits only, and a number that fits.
bool ParseContentLength(std::string_view text, uint64_t& out) {
  if (text.empty() || text.size() > 18) return false;
  out = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    out = out * 10 + uint64_t(c - '0');
  }
  return true;
}

void End(DownloadResult& r, DownloadStatus status, std::string why) {
  r.status = status;
  r.error = std::move(why);
}

// The body of a 200 reply into the .part, and the .part onto its name.
void Stream(const DownloadRequest& q, DownloadTransport& t, const TransportReply& reply, const fs::path& part, DownloadResult& r) {
  uint64_t announced = 0;
  const bool known = !reply.content_length.empty();
  if (known && !ParseContentLength(reply.content_length, announced)) return End(r, DownloadStatus::kNetwork, "the reply's Content-Length isn't a number");
  if (known && announced > q.max_bytes) {
    return End(r, DownloadStatus::kTooLarge, "the reply says " + std::to_string(announced) + " bytes, over the cap of " + std::to_string(q.max_bytes));
  }
  if (known && q.exact_size && announced != q.max_bytes) {
    return End(r, DownloadStatus::kTruncated, "the reply says " + std::to_string(announced) + " bytes, not the " + std::to_string(q.max_bytes) + " asked for");
  }
  const uint64_t total = known ? announced : q.exact_size ? q.max_bytes : 0;
  DurableFile file;
  if (Faulted(q, "download-open") || !file.Open(part)) return End(r, DownloadStatus::kDisk, "cannot write " + PathToUtf8(part.filename()));
  std::vector<char> buffer(256 * 1024);
  for (;;) {
    if (Cancelled(q)) return End(r, DownloadStatus::kCancelled, "cancelled");
    size_t got = 0;
    std::string why;
    const DownloadStatus s = t.Read(buffer.data(), buffer.size(), got, q.stall_ms, q.cancel, why);
    if (s != DownloadStatus::kOk) return End(r, s, "after " + std::to_string(r.bytes) + " bytes: " + why);
    if (got == 0) break;
    if (r.bytes + got > q.max_bytes) return End(r, DownloadStatus::kTooLarge, "more than the cap of " + std::to_string(q.max_bytes) + " bytes arrived");
    if (known && r.bytes + got > announced) {
      return End(r, DownloadStatus::kTruncated, "more bytes arrived than the " + std::to_string(announced) + " the reply said");
    }
    if (Faulted(q, "download-write") || !file.Write(buffer.data(), got)) {
      return End(r, DownloadStatus::kDisk, "write error on " + PathToUtf8(part.filename()) + " (disk full?)");
    }
    r.bytes += got;
    if (q.progress) q.progress(r.bytes, total);
  }
  if (known && r.bytes != announced) {
    return End(r, DownloadStatus::kTruncated, "the connection ended at " + std::to_string(r.bytes) + " of " + std::to_string(announced) + " bytes");
  }
  if (q.exact_size && r.bytes != q.max_bytes) {
    return End(r, DownloadStatus::kTruncated, "the transfer ended at " + std::to_string(r.bytes) + " of " + std::to_string(q.max_bytes) + " bytes");
  }
  if (Faulted(q, "download-flush") || !file.Finish()) return End(r, DownloadStatus::kDisk, "write error on " + PathToUtf8(part.filename()) + " (disk full?)");
  t.Close();
  // Antivirus often holds a file that was just written for a moment.
  std::error_code ec;
  if (Faulted(q, "download-rename")) {
    ec = std::make_error_code(std::errc::io_error);
  } else {
    for (int i = 0; i < 10; ++i) {
      if (i) std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (Cancelled(q)) return End(r, DownloadStatus::kCancelled, "cancelled");
      fs::rename(LongPath(part), LongPath(q.dest), ec);
      if (!ec) break;
    }
  }
  if (ec) return End(r, DownloadStatus::kDisk, "cannot rename to " + PathToUtf8(q.dest.filename()) + ": " + ec.message());
  r.status = DownloadStatus::kOk;
  r.error.clear();
}

// Opens url, following redirects by the rules, one at a time. On kOk the transport holds a reply that isn't a
// redirect, and final_url is the address it came from.
DownloadStatus OpenFollowing(DownloadTransport& t, std::string url, const ByteRange* range, bool any_first_host, int stall_ms,
                             const std::atomic<bool>* cancel, TransportReply& reply, std::string& final_url, std::vector<std::string>& hosts,
                             int& http_status, std::string& why) {
  for (int hop = 0;; ++hop) {
    if (cancel && cancel->load()) {
      why = "cancelled";
      return DownloadStatus::kCancelled;
    }
    HttpsAddress to;
    const std::string problem = hop == 0 && any_first_host ? ParseHttpsAddress(url, to) : DownloadTargetProblem(url, &to);
    if (!problem.empty()) {
      why = std::string(hop ? "a redirect was refused: " : "the address was refused: ") + problem;
      return DownloadStatus::kHostRefused;
    }
    hosts.push_back(to.host);
    reply = TransportReply{};
    const DownloadStatus s = t.Open(to, range, stall_ms, cancel, reply, why);
    if (s != DownloadStatus::kOk) return s;
    http_status = reply.status;
    if (IsRedirect(reply.status)) {
      t.Close();
      if (hop == kMaxDownloadRedirects) {
        why = "more than " + std::to_string(kMaxDownloadRedirects) + " redirects";
        return DownloadStatus::kTooManyRedirects;
      }
      if (reply.location.empty()) {
        why = "a redirect without an address";
        return DownloadStatus::kHttpStatus;
      }
      url = std::move(reply.location);
      continue;
    }
    final_url = std::move(url);
    return DownloadStatus::kOk;
  }
}

void Transfer(const DownloadRequest& q, DownloadTransport& t, const fs::path& part, DownloadResult& r) {
  TransportReply reply;
  std::string final_url, why;
  const DownloadStatus s = OpenFollowing(t, q.url, nullptr, q.any_first_host, q.stall_ms, q.cancel, reply, final_url, r.hosts, r.http_status, why);
  if (s != DownloadStatus::kOk) return End(r, s, why);
  if (reply.status != 200) return End(r, DownloadStatus::kHttpStatus, "HTTP " + std::to_string(reply.status) + " from " + r.hosts.back());
  Stream(q, t, reply, part, r);
}

// "bytes <first>-<last>/<total>": false for anything else, an unknown total ("*") included.
bool ParseContentRange(std::string_view text, uint64_t& first, uint64_t& last, uint64_t& total) {
  if (text.substr(0, 6) != "bytes ") return false;
  text.remove_prefix(6);
  const size_t dash = text.find('-'), slash = text.find('/');
  if (dash == std::string_view::npos || slash == std::string_view::npos || dash > slash) return false;
  return ParseContentLength(text.substr(0, dash), first) && ParseContentLength(text.substr(dash + 1, slash - dash - 1), last) &&
         ParseContentLength(text.substr(slash + 1), total);
}

void RemovePart(const fs::path& part) {
  const fs::path p = LongPath(part);
  for (int i = 0; i < 5; ++i) {
    if (i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::error_code ec;
    fs::remove(p, ec);
    if (!ec) return;
  }
}

}  // namespace

std::unique_ptr<DownloadTransport> MakeHttpsTransport(const std::string& user_agent) { return MakeSystemTransport(user_agent); }

DownloadResult HttpsDownload(const DownloadRequest& q) {
  DownloadResult r;
  std::unique_ptr<DownloadTransport> own;
  DownloadTransport* t = q.transport;
  if (!t) {
    own = MakeSystemTransport();
    t = own.get();
  }
  if (!t) {
    End(r, DownloadStatus::kNotAvailable, "HTTPS is not available on this system");
    return r;
  }
  fs::path part = q.dest;
  part += ".part";
  Transfer(q, *t, part, r);
  t->Close();
  if (r.status != DownloadStatus::kOk) RemovePart(part);
  return r;
}

// --- Byte ranges -----------------------------------------------------------------------------------------------------

HttpsRangeReader::HttpsRangeReader(RangeReaderOptions options) : o_(std::move(options)) {
  t_ = o_.transport;
  if (!t_) {
    own_ = MakeSystemTransport();
    t_ = own_.get();
  }
}

HttpsRangeReader::~HttpsRangeReader() {
  if (t_) t_->Close();
}

DownloadStatus HttpsRangeReader::Once(const std::string& url, uint64_t offset, uint64_t size, const std::function<bool(const void*, size_t)>& sink,
                                      bool first_hop_free, std::string& final_url, std::string& why) {
  ++requests_;
  const ByteRange range{offset, offset + size - 1};
  TransportReply reply;
  DownloadStatus s = OpenFollowing(*t_, url, &range, first_hop_free, o_.stall_ms, o_.cancel, reply, final_url, hosts_, http_status_, why);
  if (s != DownloadStatus::kOk) return s;
  if (reply.status == 200) {
    why = "the server sent the whole file, not the range asked for";
    return DownloadStatus::kNoRange;
  }
  if (reply.status == 416) {
    why = "the server refused the range (HTTP 416): the file is shorter than the signed size";
    return DownloadStatus::kChanged;
  }
  if (reply.status != 206) {
    why = "HTTP " + std::to_string(reply.status) + " from " + hosts_.back();
    return DownloadStatus::kHttpStatus;
  }
  uint64_t first = 0, last = 0, total = 0, length = 0;
  if (!ParseContentRange(reply.content_range, first, last, total)) {
    why = "a 206 without a usable Content-Range: '" + reply.content_range + "'";
    return DownloadStatus::kNoRange;
  }
  if (total != o_.total) {
    why = "the file is " + std::to_string(total) + " bytes, not the signed " + std::to_string(o_.total);
    return DownloadStatus::kChanged;
  }
  if (first != range.first || last != range.last) {
    why = "the server sent bytes " + std::to_string(first) + "-" + std::to_string(last) + ", not the " + std::to_string(range.first) + "-" +
          std::to_string(range.last) + " asked for";
    return DownloadStatus::kNoRange;
  }
  if (!reply.content_length.empty() && (!ParseContentLength(reply.content_length, length) || length != size)) {
    why = "the reply's Content-Length isn't the range's";
    return DownloadStatus::kNoRange;
  }
  if (seen_ && reply.etag != etag_) {
    why = "the file's ETag changed from " + etag_ + " to " + reply.etag;
    return DownloadStatus::kChanged;
  }
  seen_ = true;
  etag_ = reply.etag;
  std::vector<char> buffer(256 * 1024);
  uint64_t got_all = 0;
  for (;;) {
    if (o_.cancel && o_.cancel->load()) {
      why = "cancelled";
      return DownloadStatus::kCancelled;
    }
    size_t got = 0;
    s = t_->Read(buffer.data(), buffer.size(), got, o_.stall_ms, o_.cancel, why);
    if (s != DownloadStatus::kOk) {
      why = "after " + std::to_string(got_all) + " bytes of a range: " + why;
      return s;
    }
    if (got == 0) break;
    if (got_all + got > size) {
      why = "more bytes arrived than the range asked for";
      return DownloadStatus::kTruncated;
    }
    bytes_ += got;
    got_all += got;
    if ((o_.fault && o_.fault("range-write", std::to_string(offset))) || !sink(buffer.data(), got)) {
      why = "the bytes couldn't be written (disk full?)";
      return DownloadStatus::kDisk;
    }
  }
  if (got_all != size) {
    why = "the range ended at " + std::to_string(got_all) + " of " + std::to_string(size) + " bytes";
    return DownloadStatus::kTruncated;
  }
  t_->Close();
  return DownloadStatus::kOk;
}

DownloadStatus HttpsRangeReader::Read(uint64_t offset, uint64_t size, const std::function<bool(const void*, size_t)>& sink, std::string* why) {
  std::string w;
  const auto end = [&](DownloadStatus s) {
    if (t_) t_->Close();
    if (why) *why = w;
    return s;
  };
  if (!t_) {
    w = "HTTPS is not available on this system";
    return end(DownloadStatus::kNotAvailable);
  }
  if (size == 0 || offset > o_.total || size > o_.total - offset) {
    w = "a range outside the file";
    return end(DownloadStatus::kNoRange);
  }
  if (o_.fault && o_.fault("range-read", std::to_string(offset))) {
    w = "a test's failure";
    return end(DownloadStatus::kNetwork);
  }
  if (!direct_.empty()) {
    // A range that broke off part-way has given bytes to the sink already, so only a refusal with no body is asked
    // again: an expired address answers 403 or the like.
    const uint64_t before = bytes_;
    std::string final_url;
    const DownloadStatus s = Once(direct_, offset, size, sink, false, final_url, w);
    if (s == DownloadStatus::kOk || s != DownloadStatus::kHttpStatus || bytes_ != before) return end(s);
    t_->Close();
    direct_.clear();
  }
  std::string final_url;
  const DownloadStatus s = Once(o_.url, offset, size, sink, o_.any_first_host, final_url, w);
  if (s == DownloadStatus::kOk && final_url != o_.url) direct_ = final_url;
  return end(s);
}

}  // namespace fm4setup
