// FM4ever Setup: HTTPS through libcurl where WinHTTP isn't there (Linux): the update check's GET,
// and the update's download transport. The library is the system's, loaded at run time (LoadSystemCurl): setup has
// no link-time dependency on it and keeps working without it (the check and the update are then not offered, as when
// offline). Only the few libcurl calls below are used, declared here by their C ABI, so no curl header is needed
// either. The requests take the functions as a table, so the unit tests drive them with a fake one: no network in
// the tests.
#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "fm4setup/https_download.h"
#include "fm4setup/update_check.h"

namespace fm4setup {

// libcurl's C functions, as dlsym returns them (curl/curl.h, stable since libcurl 7.x). CURL*, CURLM* and
// curl_slist* are opaque here; the return values are CURLcode / CURLMcode (0 = OK).
struct CurlApi {
  int (*global_init)(long flags) = nullptr;
  void* (*easy_init)() = nullptr;
  int (*easy_setopt)(void* curl, int option, ...) = nullptr;
  int (*easy_perform)(void* curl) = nullptr;
  int (*easy_getinfo)(void* curl, int info, ...) = nullptr;
  void (*easy_cleanup)(void* curl) = nullptr;
  const char* (*easy_strerror)(int code) = nullptr;
  void* (*slist_append)(void* list, const char* text) = nullptr;
  void (*slist_free_all)(void* list) = nullptr;
  // The download: the multi interface, so a transfer is read in pieces and can be left at any moment.
  // All in libcurl since 7.28 (2012) but multi_poll (7.66); multi_wait stands in for it.
  int (*easy_pause)(void* curl, int bitmask) = nullptr;
  void* (*multi_init)() = nullptr;
  int (*multi_add_handle)(void* multi, void* curl) = nullptr;
  int (*multi_remove_handle)(void* multi, void* curl) = nullptr;
  int (*multi_perform)(void* multi, int* running) = nullptr;
  int (*multi_wait)(void* multi, void* extra_fds, unsigned extra_nfds, int timeout_ms, int* numfds) = nullptr;
  int (*multi_poll)(void* multi, void* extra_fds, unsigned extra_nfds, int timeout_ms, int* numfds) = nullptr;  // optional
  void* (*multi_info_read)(void* multi, int* msgs_in_queue) = nullptr;
  int (*multi_cleanup)(void* multi) = nullptr;
  bool complete() const {
    return global_init && easy_init && easy_setopt && easy_perform && easy_getinfo && easy_cleanup && easy_strerror &&
           slist_append && slist_free_all;
  }
  bool can_download() const {
    return complete() && easy_pause && multi_init && multi_add_handle && multi_remove_handle && multi_perform && multi_wait &&
           multi_info_read && multi_cleanup;
  }
};

// curl_multi_info_read's CURLMsg (an enum, the handle, a union holding the CURLcode).
struct CurlMessage {
  int msg;  // 1: CURLMSG_DONE
  void* easy_handle;
  union {
    void* whatever;
    int result;
  } data;
};

// The option, info and result numbers used (curl/curl.h; fixed by libcurl's ABI).
namespace curl {
constexpr int kOptWriteData = 10001;           // CURLOPT_WRITEDATA
constexpr int kOptUrl = 10002;                 // CURLOPT_URL
constexpr int kOptErrorBuffer = 10010;         // CURLOPT_ERRORBUFFER
constexpr int kOptUserAgent = 10018;           // CURLOPT_USERAGENT
constexpr int kOptHttpHeader = 10023;          // CURLOPT_HTTPHEADER
constexpr int kOptWriteFunction = 20011;       // CURLOPT_WRITEFUNCTION
constexpr int kOptLowSpeedLimit = 19;          // CURLOPT_LOW_SPEED_LIMIT
constexpr int kOptLowSpeedTime = 20;           // CURLOPT_LOW_SPEED_TIME
constexpr int kOptFollowLocation = 52;         // CURLOPT_FOLLOWLOCATION
constexpr int kOptMaxRedirs = 68;              // CURLOPT_MAXREDIRS
constexpr int kOptNoSignal = 99;               // CURLOPT_NOSIGNAL
constexpr int kOptTimeoutMs = 155;             // CURLOPT_TIMEOUT_MS
constexpr int kOptConnectTimeoutMs = 156;      // CURLOPT_CONNECTTIMEOUT_MS
constexpr int kOptProtocols = 181;             // CURLOPT_PROTOCOLS (before libcurl 7.85)
constexpr int kOptRedirProtocols = 182;        // CURLOPT_REDIR_PROTOCOLS (before libcurl 7.85)
constexpr int kOptProtocolsStr = 10318;        // CURLOPT_PROTOCOLS_STR (libcurl 7.85 and later)
constexpr int kOptRedirProtocolsStr = 10319;   // CURLOPT_REDIR_PROTOCOLS_STR
constexpr long kProtoHttps = 2;                // CURLPROTO_HTTPS
constexpr int kInfoResponseCode = 0x200002;    // CURLINFO_RESPONSE_CODE (a long)
constexpr long kGlobalDefault = 3;             // CURL_GLOBAL_DEFAULT
constexpr int kOk = 0;                         // CURLE_OK
constexpr int kWriteError = 23;                // CURLE_WRITE_ERROR
constexpr int kUnknownOption = 48;             // CURLE_UNKNOWN_OPTION
constexpr size_t kErrorSize = 256;             // CURL_ERROR_SIZE
// The download's.
constexpr int kOptRange = 10007;               // CURLOPT_RANGE ("first-last")
constexpr int kOptHeaderData = 10029;          // CURLOPT_HEADERDATA
constexpr int kOptHeaderFunction = 20079;      // CURLOPT_HEADERFUNCTION
constexpr int kOptPathAsIs = 234;              // CURLOPT_PATH_AS_IS
constexpr size_t kWritePause = 0x10000001;     // CURL_WRITEFUNC_PAUSE
constexpr int kPauseContinue = 0;              // CURLPAUSE_CONT
constexpr int kMsgDone = 1;                    // CURLMSG_DONE
// CURLcodes the download tells apart (the rest is kNetwork).
constexpr int kCouldntResolveProxy = 5;        // CURLE_COULDNT_RESOLVE_PROXY
constexpr int kCouldntResolveHost = 6;         // CURLE_COULDNT_RESOLVE_HOST
constexpr int kCouldntConnect = 7;             // CURLE_COULDNT_CONNECT
constexpr int kPeerFailedVerification = 60;    // CURLE_PEER_FAILED_VERIFICATION (51 before 7.62)
constexpr int kSslCertProblemOld = 51;         // CURLE_SSL_PEER_CERTIFICATE (merged into 60)
constexpr int kSslCacertBadFile = 77;          // CURLE_SSL_CACERT_BADFILE
constexpr int kSslIssuerError = 83;            // CURLE_SSL_ISSUER_ERROR
constexpr int kSslInvalidCertStatus = 91;      // CURLE_SSL_INVALIDCERTSTATUS
}  // namespace curl

// HttpsGet's contract (update_check.h) on these functions: https:// only (refused before anything is
// sent), the system's certificates and proxy (libcurl's defaults: its CA bundle, the *_proxy variables),
// no cookies or credentials, User-Agent and Accept as given, redirects followed to https:// only. Each
// step gives up after timeout_ms: the connection (name lookup, connect, TLS) and the reply stalling
// (under a byte a second for that long), and the whole request after four times that. A body over
// max_body is an error, as on Windows.
HttpsReply CurlHttpsGet(const CurlApi& api, const std::string& url, const std::string& user_agent,
                        const std::string& accept, int timeout_ms, size_t max_body);

// The update's DownloadTransport (https_download.h) on these functions (null if api can't download): WinHTTP's
// contract on Linux. One GET per Open with no redirect followed (HttpsDownload follows each, by its host rules),
// "Range: bytes=first-last" when asked, https only, the system's certificates and proxy, no cookies or credentials,
// the User-Agent given, Accept-Encoding identity (a body's size must be the one the reply names). The reply's
// status, Location, Content-Length, Content-Range and ETag come from its headers. The body comes through a buffer of
// at most a few MB (curl paused while it is full). A blocked wait looks at the cancel every 25 ms and gives up after
// stall_ms with nothing received.
std::unique_ptr<DownloadTransport> MakeCurlTransport(const CurlApi& api, const std::string& user_agent = "FM4ever-Setup");

// The system's libcurl (libcurl.so.4, else libcurl-gnutls.so.4), loaded once and kept; null when there
// is none (or it lacks a function of complete() above; can_download() says whether the download's are there too).
// curl_global_init has run on it. Not on Windows (WinHTTP).
const CurlApi* LoadSystemCurl();

}  // namespace fm4setup
