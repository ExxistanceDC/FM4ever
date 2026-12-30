// FM4ever Setup (8 and 9): a streaming HTTPS download
// to a file. Windows: WinHTTP in its asynchronous mode, so a cancel never waits for a blocked call. Linux:
// the system's libcurl through its multi interface, likewise (curl_https.h). macOS reports "not available".
//
// The file appears under its name only after a complete, size-checked transfer: it is written to <dest>.part and
// renamed, and a failed or cancelled run removes the .part. Redirects are followed here, one at a time, each target
// checked first. The host rules are constants in the code: no setting, environment variable, option or file changes
// them.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

// What a transfer ended in. The error text that goes with it is for the log; wording for players is the app's.
enum class DownloadStatus {
  kOk,
  kCancelled,
  kOffline,           // no such name, or the host can't be reached
  kNetwork,           // anything else on the way: a reset connection, a stall (no bytes for the stall time)
  kCertificate,       // the secure connection was refused: an expired, unknown or wrong certificate
  kHostRefused,       // an address or redirect target outside the rules below
  kTooManyRedirects,  // more than kMaxDownloadRedirects
  kHttpStatus,        // a reply other than 200 or a redirect (the result's http_status says which)
  kTooLarge,          // over the caller's cap, by Content-Length or by what arrived
  kTruncated,         // fewer (or more) bytes than Content-Length or the exact size asked for
  kDisk,              // the file couldn't be written or renamed: the disk is full, most likely
  kNotAvailable,      // no HTTPS on this system
  kNoRange,           // HttpsRangeReader: the server ignored or refused the byte range (a 200, a 416, another range)
  kChanged,           // HttpsRangeReader: the file changed between two requests (another ETag or total size)
};
const char* DownloadStatusName(DownloadStatus status);  // one word for logs and the dev tool

inline constexpr int kMaxDownloadRedirects = 5;
inline constexpr int kDownloadStallMs = 30000;  // no bytes for this long; never a limit on the whole transfer

// --- The address rules (pure functions) ------------------------------------------------------------------------

struct HttpsAddress {
  std::string host;  // lower case
  int port = 443;
  std::string target;  // the path and query as given, starting with '/'; a fragment is dropped
};

// Empty when url is an https address of the strict form: plain ASCII with no spaces, control characters or
// backslashes anywhere, no user name, a host of letters, digits, '-' and single dots (no percent-encoding, no trailing
// dot, no brackets), an optional port. Otherwise why not. Relative addresses aren't addresses here.
std::string ParseHttpsAddress(std::string_view url, HttpsAddress& out);

// github.com and *.githubusercontent.com, case-insensitively, on a dot boundary.
bool IsDownloadHostAllowed(std::string_view host);

// Why this address may not be fetched (empty: it may): ParseHttpsAddress's rules, port 443, an allowed host.
std::string DownloadTargetProblem(std::string_view url, HttpsAddress* out = nullptr);

// "https://<host>/<owner>/<repo>/releases/download/" for a repository written <host>/<owner>/<repo>. Empty if it
// isn't of that form.
std::string ReleaseAssetPrefix(std::string_view repo);

// Why this address isn't a release asset of that repository (empty: it is): DownloadTargetProblem, then exactly
// <prefix><tag>/<name>, in plain characters with no query, fragment or dot-segments. expected_name, if given, must be
// the name.
std::string AssetAddressProblem(std::string_view url, std::string_view repo, std::string_view expected_name = {});

// --- The transport: one GET without redirects. WinHTTP on Windows; tests and the dev tool give their own -----------

// Bytes first to last, both included, as HTTP's Range header writes them.
struct ByteRange {
  uint64_t first = 0, last = 0;
};

struct TransportReply {
  int status = 0;
  std::string location;        // the Location header, if any
  std::string content_length;  // the Content-Length header as sent, empty if none
  std::string content_range;   // the Content-Range header as sent, empty if none
  std::string etag;            // the ETag header as sent, empty if none
};

class DownloadTransport {
 public:
  virtual ~DownloadTransport() = default;
  // Sends the request (with "Range: bytes=first-last" when range is given) and waits for the headers. A blocked wait
  // returns kCancelled within a moment of *cancel turning true, and kNetwork after stall_ms with nothing received.
  // why: for the log.
  virtual DownloadStatus Open(const HttpsAddress& to, const ByteRange* range, int stall_ms, const std::atomic<bool>* cancel,
                              TransportReply& reply, std::string& why) = 0;
  // The next bytes of the body, as Open's waits. got == 0 with kOk is the end of the body.
  virtual DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int stall_ms, const std::atomic<bool>* cancel,
                              std::string& why) = 0;
  // Ends this request. Open may be called again after it.
  virtual void Close() = 0;
};

// The system's: WinHTTP on Windows, libcurl on Linux when the system has it; null elsewhere and without it. user_agent:
// the name the requests give.
std::unique_ptr<DownloadTransport> MakeHttpsTransport(const std::string& user_agent);

// --- The download ----------------------------------------------------------------------------------------------

struct DownloadRequest {
  std::string url;
  std::filesystem::path dest;  // its folder must exist
  uint64_t max_bytes = 0;      // the hard cap: stops as soon as it would be passed
  bool exact_size = false;     // the file must be exactly max_bytes long, or it fails
  const std::atomic<bool>* cancel = nullptr;
  std::function<void(uint64_t done, uint64_t total)> progress;  // total 0: not known
  int stall_ms = kDownloadStallMs;
  // Tests and the dev tool: the transport to use (null: the system's), any https host as the first address (not its
  // redirects), and, as in UpdateControl, a failure or a stop on the spot at a named point.
  DownloadTransport* transport = nullptr;
  bool any_first_host = false;
  std::function<bool(std::string_view point, std::string_view path)> fault;
};

struct DownloadResult {
  DownloadStatus status = DownloadStatus::kNetwork;
  int http_status = 0;  // the last reply's
  uint64_t bytes = 0;   // received, on kOk the file's size
  std::string error;    // for the log
  std::vector<std::string> hosts;  // each host asked, in order
};

// The address, port and every redirect are held to DownloadTargetProblem. With no <dest> and no <dest>.part on any
// result but kOk (<dest> from before stays, untouched). A stop on the spot from fault leaves the .part, as a power
// cut would.
DownloadResult HttpsDownload(const DownloadRequest& request);

// --- Byte ranges of one file (an update downloads only the zip's entries that changed) -----------------
//
// One request per Read, with "Range: bytes=a-b". Redirects are followed as HttpsDownload follows them, each target held
// to DownloadTargetProblem. The last target is asked directly for the next range; if it stops answering with a 206
// (GitHub's file addresses carry a signature that expires after a few minutes), the first address is asked again, once.
// Every reply must be a 206 for exactly the range asked, of a file of exactly `total` bytes, with the ETag the first
// reply had: anything else is kNoRange or kChanged, and the caller downloads the whole file instead. Where HttpsDownload
// has no transport (macOS, a Linux without libcurl), kNotAvailable.
struct RangeReaderOptions {
  std::string url;
  uint64_t total = 0;  // the file's size, signed: Content-Range must name it
  const std::atomic<bool>* cancel = nullptr;
  int stall_ms = kDownloadStallMs;
  DownloadTransport* transport = nullptr;  // null: the system's
  bool any_first_host = false;             // the dev tool only, as DownloadRequest's
  // Tests: a failure (true) or a stop on the spot (a throw) at "range-read" (before a range is asked for) and
  // "range-write" (each piece that arrives), with the range's first byte in words.
  std::function<bool(std::string_view point, std::string_view what)> fault;
};

class HttpsRangeReader {
 public:
  explicit HttpsRangeReader(RangeReaderOptions options);
  ~HttpsRangeReader();
  HttpsRangeReader(const HttpsRangeReader&) = delete;
  HttpsRangeReader& operator=(const HttpsRangeReader&) = delete;

  // Bytes [offset, offset + size) of the file, in order, to sink (false from sink stops it: kDisk). why: for the log.
  DownloadStatus Read(uint64_t offset, uint64_t size, const std::function<bool(const void* data, size_t n)>& sink, std::string* why);

  uint64_t bytes() const { return bytes_; }  // body bytes received over every Read, a failed one included
  int requests() const { return requests_; }  // ranges asked for, a retry counting again
  const std::vector<std::string>& hosts() const { return hosts_; }
  int http_status() const { return http_status_; }

 private:
  DownloadStatus Once(const std::string& url, uint64_t offset, uint64_t size, const std::function<bool(const void*, size_t)>& sink, bool first_hop_free,
                      std::string& final_url, std::string& why);
  RangeReaderOptions o_;
  std::unique_ptr<DownloadTransport> own_;
  DownloadTransport* t_ = nullptr;
  std::string direct_;  // the last redirect's target, asked directly
  std::string etag_;
  bool seen_ = false;  // a good reply has set etag_
  uint64_t bytes_ = 0;
  int requests_ = 0;
  int http_status_ = 0;
  std::vector<std::string> hosts_;
};

}  // namespace fm4setup
