// FM4ever Setup: the address rules of the download (see https_download.h). A file of their own: the
// update check uses them, and with them alone setup holds no download code until something calls it.
#include "fm4setup/https_download.h"

#include <algorithm>

namespace fm4setup {

namespace {

// The second lock on where a release comes from (the signature is the first). The hosts GitHub serves release files
// from; if GitHub changes them, the download is refused and the release page is still there.
constexpr std::string_view kAllowedHost = "github.com";
constexpr std::string_view kAllowedHostSuffix = ".githubusercontent.com";

constexpr size_t kMaxAddressChars = 8192;  // GitHub's signed file addresses run to about a thousand

char LowerChar(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

std::string LowerAscii(std::string_view text) {
  std::string s(text);
  for (char& c : s) c = LowerChar(c);
  return s;
}

bool IsLabelChar(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }

bool IsHostName(std::string_view host) {
  if (host.empty() || host.size() > 253) return false;
  size_t at = 0;
  for (;;) {
    size_t end = host.find('.', at);
    if (end == std::string_view::npos) end = host.size();
    const std::string_view label = host.substr(at, end - at);
    if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
    if (!std::all_of(label.begin(), label.end(), IsLabelChar)) return false;
    if (end == host.size()) return true;
    at = end + 1;
  }
}

// A part of an asset's address: no percent-encoding, query or dot-segment can pass.
bool IsPlainSegment(std::string_view s) {
  if (s.empty() || s == "." || s == "..") return false;
  return std::all_of(s.begin(), s.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == '+';
  });
}

}  // namespace

std::string ParseHttpsAddress(std::string_view url, HttpsAddress& out) {
  if (url.size() > kMaxAddressChars) return "the address is too long";
  for (const char c : url) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u >= 0x7F) return "the address holds a space, a control character or a non-ASCII character";
    if (c == '\\') return "the address holds a backslash";
  }
  constexpr std::string_view kScheme = "https://";
  if (url.size() < kScheme.size() || LowerAscii(url.substr(0, kScheme.size())) != kScheme) return "not an https address";
  url.remove_prefix(kScheme.size());

  const size_t authority_end = url.find_first_of("/?#");
  const std::string_view authority = url.substr(0, authority_end);
  if (authority.empty()) return "the address has no host";
  if (authority.find('@') != std::string_view::npos) return "the address holds a user name";
  if (authority.find('%') != std::string_view::npos) return "the address's host is percent-encoded";

  HttpsAddress a;
  std::string_view host = authority;
  const size_t colon = authority.find(':');
  if (colon != std::string_view::npos) {
    host = authority.substr(0, colon);
    const std::string_view port = authority.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.front() == '0' ||
        !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) {
      return "the address has a bad port";
    }
    a.port = 0;
    for (const char c : port) a.port = a.port * 10 + (c - '0');
    if (a.port > 65535) return "the address has a bad port";
  }
  a.host = LowerAscii(host);
  if (!IsHostName(a.host)) return "the address has a bad host";

  std::string_view rest = authority_end == std::string_view::npos ? std::string_view() : url.substr(authority_end);
  rest = rest.substr(0, rest.find('#'));
  a.target = rest.empty() || rest.front() != '/' ? "/" + std::string(rest) : std::string(rest);
  out = std::move(a);
  return {};
}

bool IsDownloadHostAllowed(std::string_view host) {
  const std::string h = LowerAscii(host);
  if (h == kAllowedHost) return true;
  // A label of its own before the suffix: the dot is part of what's compared, and the bare domain isn't on the list.
  return h.size() > kAllowedHostSuffix.size() && h.compare(h.size() - kAllowedHostSuffix.size(), kAllowedHostSuffix.size(), kAllowedHostSuffix) == 0 &&
         IsHostName(h);
}

std::string DownloadTargetProblem(std::string_view url, HttpsAddress* out) {
  HttpsAddress a;
  std::string problem = ParseHttpsAddress(url, a);
  if (!problem.empty()) return problem;
  if (a.port != 443) return "the address names a port other than 443";
  if (!IsDownloadHostAllowed(a.host)) return "the host " + a.host + " isn't one GitHub serves releases from";
  if (out) *out = std::move(a);
  return {};
}

std::string ReleaseAssetPrefix(std::string_view repo) {
  const size_t one = repo.find('/');
  if (one == std::string_view::npos) return {};
  const size_t two = repo.find('/', one + 1);
  if (two == std::string_view::npos || repo.find('/', two + 1) != std::string_view::npos) return {};
  if (!IsHostName(LowerAscii(repo.substr(0, one))) || !IsPlainSegment(repo.substr(one + 1, two - one - 1)) || !IsPlainSegment(repo.substr(two + 1))) {
    return {};
  }
  return "https://" + std::string(repo) + "/releases/download/";
}

std::string AssetAddressProblem(std::string_view url, std::string_view repo, std::string_view expected_name) {
  const std::string prefix = ReleaseAssetPrefix(repo);
  HttpsAddress want;
  if (prefix.empty() || !ParseHttpsAddress(prefix, want).empty()) return "the configured repository isn't usable";
  HttpsAddress a;
  std::string problem = DownloadTargetProblem(url, &a);
  if (!problem.empty()) return problem;
  if (a.host != want.host) return "the address isn't on the configured repository's host";
  if (a.target.rfind(want.target, 0) != 0) return "the address isn't under the configured repository's downloads";
  if (url.find('#') != std::string_view::npos) return "the address holds a fragment";
  const std::string_view rest = std::string_view(a.target).substr(want.target.size());
  const size_t slash = rest.find('/');
  if (slash == std::string_view::npos) return "the address isn't <tag>/<name>";
  const std::string_view tag = rest.substr(0, slash), name = rest.substr(slash + 1);
  if (!IsPlainSegment(tag) || !IsPlainSegment(name)) return "the address isn't a plain <tag>/<name>";
  if (!expected_name.empty() && name != expected_name) return "the address names another file";
  return {};
}

}  // namespace fm4setup
