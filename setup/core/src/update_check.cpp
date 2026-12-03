// FM4ever Setup: the update checker's core (update_check.h).
#include "fm4setup/update_check.h"

#include <algorithm>
#include <exception>

#include "fm4setup/curl_https.h"
#include "fm4setup/https_download.h"
#include "fm4setup/json.h"
#include "winhttp_common.h"

#ifndef FM4EVER_RELEASES_REPO
#error FM4EVER_RELEASES_REPO comes from setup/CMakeLists.txt
#endif

namespace fm4setup {

// ---------------------------------------------------------------------------------- HTTPS

#ifdef _WIN32

namespace {

struct Handle {
  HINTERNET h = nullptr;
  ~Handle() {
    if (h) WinHttpCloseHandle(h);
  }
};

}  // namespace

bool HttpsAvailable() { return true; }

HttpsReply HttpsGet(const std::string& url, const std::string& user_agent, const std::string& accept,
                    int timeout_ms, size_t max_body) {
  HttpsReply r;
  const std::wstring wurl = WinHttpWide(url);
  URL_COMPONENTS uc = {};
  uc.dwStructSize = sizeof(uc);
  uc.dwHostNameLength = DWORD(-1);
  uc.dwUrlPathLength = DWORD(-1);
  uc.dwExtraInfoLength = DWORD(-1);
  if (wurl.empty() || !WinHttpCrackUrl(wurl.c_str(), DWORD(wurl.size()), 0, &uc)) {
    r.error = WinHttpError("reading the address", GetLastError());
    return r;
  }
  if (uc.nScheme != INTERNET_SCHEME_HTTPS) {
    r.error = "not an https address";
    return r;
  }
  const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
  std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
  if (uc.lpszExtraInfo && uc.dwExtraInfoLength) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
  if (path.empty()) path = L"/";

  Handle session;
  session.h = OpenWinHttpSession(user_agent, 0);
  if (!session.h) {
    r.error = WinHttpError("starting WinHTTP", GetLastError());
    return r;
  }
  WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  Handle connect;
  connect.h = WinHttpConnect(session.h, host.c_str(), uc.nPort, 0);
  if (!connect.h) {
    r.error = WinHttpError("connecting", GetLastError());
    return r;
  }
  Handle req;
  req.h = WinHttpOpenRequest(connect.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
  if (!req.h) {
    r.error = WinHttpError("opening the request", GetLastError());
    return r;
  }
  KeepRequestAnonymous(req.h);
  const std::wstring headers = accept.empty() ? std::wstring() : L"Accept: " + WinHttpWide(accept);
  if (!WinHttpSendRequest(req.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                          headers.empty() ? 0 : DWORD(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    r.error = WinHttpError("sending the request", GetLastError());
    return r;
  }
  if (!WinHttpReceiveResponse(req.h, nullptr)) {
    r.error = WinHttpError("receiving the reply", GetLastError());
    return r;
  }
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                           &status, &size, WINHTTP_NO_HEADER_INDEX)) {
    r.error = WinHttpError("reading the reply's status", GetLastError());
    return r;
  }
  r.status = int(status);
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req.h, &avail)) {
      r.error = WinHttpError("reading the reply", GetLastError());
      return r;
    }
    if (avail == 0) break;
    if (r.body.size() + avail > max_body) {
      r.error = "the reply is larger than " + std::to_string(max_body) + " bytes";
      return r;
    }
    const size_t at = r.body.size();
    r.body.resize(at + avail);
    DWORD got = 0;
    if (!WinHttpReadData(req.h, r.body.data() + at, avail, &got)) {
      r.error = WinHttpError("reading the reply", GetLastError());
      return r;
    }
    r.body.resize(at + got);
  }
  r.ok = true;
  return r;
}

bool InAppUpdateAvailable() { return true; }

#elif defined(__linux__)

// Linux: the system's libcurl, loaded at run time (curl_https.h). Without it the check is
// not offered, as before.
bool HttpsAvailable() { return LoadSystemCurl() != nullptr; }

HttpsReply HttpsGet(const std::string& url, const std::string& user_agent, const std::string& accept,
                    int timeout_ms, size_t max_body) {
  const CurlApi* api = LoadSystemCurl();
  if (!api) {
    // The address is still refused first, as on Windows (nothing sent either way).
    return CurlHttpsGet(CurlApi{}, url, user_agent, accept, timeout_ms, max_body);
  }
  return CurlHttpsGet(*api, url, user_agent, accept, timeout_ms, max_body);
}

// The download, the unpack and the restart: when the system's libcurl has the download's functions too.
// Without them the check alone, as built it: the player opens the new AppImage, which updates the install.
bool InAppUpdateAvailable() {
  const CurlApi* api = LoadSystemCurl();
  return api && api->can_download();
}

#else

// macOS: not built (NSURLSession). The checker stays hidden where this is false.
bool HttpsAvailable() { return false; }

HttpsReply HttpsGet(const std::string&, const std::string&, const std::string&, int, size_t) {
  HttpsReply r;
  r.error = "HTTPS is not available on this system";
  return r;
}

bool InAppUpdateAvailable() { return false; }

#endif

// ---------------------------------------------------------------------------------- versions

bool ParseVersion(std::string_view text, std::vector<uint32_t>* parts) {
  std::vector<uint32_t> out;
  if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
  if (text.empty()) return false;
  size_t at = 0;
  for (;;) {
    size_t end = text.find('.', at);
    if (end == std::string_view::npos) end = text.size();
    const std::string_view part = text.substr(at, end - at);
    if (part.empty() || part.size() > 9) return false;
    uint32_t v = 0;
    for (const char c : part) {
      if (c < '0' || c > '9') return false;
      v = v * 10 + uint32_t(c - '0');
    }
    out.push_back(v);
    if (out.size() > 8) return false;
    if (end == text.size()) break;
    at = end + 1;
  }
  if (parts) *parts = std::move(out);
  return true;
}

int CompareVersions(std::string_view a, std::string_view b, bool* ok) {
  std::vector<uint32_t> pa, pb;
  const bool good = ParseVersion(a, &pa) && ParseVersion(b, &pb);
  if (ok) *ok = good;
  if (!good) return 0;
  const size_t n = std::max(pa.size(), pb.size());
  for (size_t i = 0; i < n; ++i) {
    const uint32_t x = i < pa.size() ? pa[i] : 0, y = i < pb.size() ? pb[i] : 0;
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

// ---------------------------------------------------------------------------------- the reply

bool ParseLatestRelease(std::string_view json, LatestRelease* out, std::string* why) {
  JsonValue v;
  std::string err;
  if (!ParseJson(json, v, &err)) {
    if (why) *why = "not JSON: " + err;
    return false;
  }
  if (!v.IsObject()) {
    if (why) *why = "not a JSON object";
    return false;
  }
  const JsonValue* tag = v.Find("tag_name");
  if (!tag || !tag->IsString() || tag->string.empty()) {
    if (why) *why = "no tag_name";
    return false;
  }
  LatestRelease r;
  r.tag = tag->string;
  r.version = r.tag;
  if (!r.version.empty() && (r.version.front() == 'v' || r.version.front() == 'V')) r.version.erase(0, 1);
  r.page = v.Str("html_url");
  r.draft = v.Bool("draft");
  r.prerelease = v.Bool("prerelease");
  const JsonValue* assets = v.Find("assets");
  if (!assets || !assets->IsArray()) {
    r.assets_problem = "the reply lists no assets";
  } else {
    for (const JsonValue& e : assets->array) {
      const JsonValue* name = e.IsObject() ? e.Find("name") : nullptr;
      const JsonValue* url = e.IsObject() ? e.Find("browser_download_url") : nullptr;
      const JsonValue* size = e.IsObject() ? e.Find("size") : nullptr;
      if (!name || !name->IsString() || !url || !url->IsString() || !size || !size->IsNumber() || size->number < 0 || size->number > 9007199254740992.0) {
        r.assets_problem = "an asset in the reply is malformed";
        r.assets.clear();
        break;
      }
      r.assets.push_back({name->string, url->string, uint64_t(size->number)});
    }
  }
  if (out) *out = std::move(r);
  return true;
}

std::string_view BuiltInReleasesRepo() { return FM4EVER_RELEASES_REPO; }

ReleaseAssetNames ReleaseAssetNamesFor(std::string_view version, ReleasePlatform platform) {
  ReleaseAssetNames n;
  if (platform == ReleasePlatform::kLinux) {
    n.zip = "FM4ever-" + std::string(version) + "-linux.zip";
    n.list = "release-linux.json";
    n.signature = "release-linux.json.sig";
  } else {
    n.zip = "FM4ever-" + std::string(version) + ".zip";
    n.list = "release.json";
    n.signature = "release.json.sig";
  }
  return n;
}

bool FindReleaseAssets(const LatestRelease& release, std::string_view version, std::string_view repo, ReleaseAssets& out, std::string* why,
                       ReleasePlatform platform) {
  const auto refuse = [&](std::string text) {
    if (why) *why = std::move(text);
    return false;
  };
  if (!release.assets_problem.empty()) return refuse(release.assets_problem);
  if (!ParseVersion(version, nullptr) || version.front() == 'v' || version.front() == 'V') return refuse("not a version");
  ReleaseAssets found;
  found.version = std::string(version);
  found.tag = release.tag;
  found.platform = platform;
  const ReleaseAssetNames names = ReleaseAssetNamesFor(found.version, platform);
  const std::string& zip_name = names.zip;
  // Picks the one asset of this name, at the one place it can be: this tag, this repository.
  const auto pick = [&](const std::string& name, ReleaseAsset& to, bool* present) {
    const ReleaseAsset* hit = nullptr;
    for (const ReleaseAsset& a : release.assets) {
      if (a.name != name) continue;
      if (hit) return refuse("the release has two files named " + name);
      hit = &a;
    }
    if (present) *present = hit != nullptr;
    if (!hit) return present != nullptr || refuse("the release has no " + name);
    const std::string problem = AssetAddressProblem(hit->url, repo, name);
    if (!problem.empty()) return refuse(name + ": " + problem);
    const std::string tail = "/" + release.tag + "/" + name;
    if (hit->url.size() < tail.size() || hit->url.compare(hit->url.size() - tail.size(), tail.size(), tail) != 0) {
      return refuse(name + ": the address isn't under this release's tag");
    }
    to = *hit;
    return true;
  };
  if (!pick(zip_name, found.zip, nullptr) || !pick(names.list, found.list, nullptr) || !pick(names.signature, found.signature, nullptr) ||
      !pick("SHA256SUMS", found.sums, &found.has_sums)) {
    return false;
  }
  out = std::move(found);
  return true;
}

UpdateCheckResult EvaluateLatestRelease(std::string_view json, std::string_view current_version,
                                        const std::string& releases_page, std::string_view repo, ReleasePlatform platform) {
  UpdateCheckResult res;
  LatestRelease rel;
  std::string why;
  if (!ParseLatestRelease(json, &rel, &why)) {
    res.why = "the reply isn't a release: " + why;
    return res;
  }
  if (rel.draft || rel.prerelease) {
    res.why = "the latest release " + rel.tag + " is a " + (rel.draft ? "draft" : "prerelease");
    return res;
  }
  bool ok = false;
  const int cmp = CompareVersions(rel.version, current_version, &ok);
  if (!ok) {
    res.why = "can't compare the release's tag \"" + rel.tag + "\" with this version \"" +
              std::string(current_version) + "\"";
    return res;
  }
  res.latest = rel.version;
  if (cmp <= 0) {
    res.kind = UpdateCheckResult::Kind::kUpToDate;
    return res;
  }
  res.kind = UpdateCheckResult::Kind::kNewer;
  // Only a page under the configured releases page is opened: the reply never picks the address.
  const bool under = !releases_page.empty() && rel.page.size() > releases_page.size() &&
                     rel.page.compare(0, releases_page.size(), releases_page) == 0 &&
                     rel.page[releases_page.size()] == '/';
  res.page = under ? rel.page : releases_page;
  res.can_update = FindReleaseAssets(rel, rel.version, repo, res.assets, &res.no_update_why, platform);
  return res;
}

UpdateCheckResult CheckForUpdate(const std::string& api_url, const std::string& releases_page,
                                 std::string_view current_version, int timeout_ms) {
  UpdateCheckResult res;
  try {
    const HttpsReply reply = HttpsGet(api_url, "FM4ever-Setup", "application/vnd.github+json", timeout_ms);
    if (!reply.ok) {
      res.why = reply.error;
      return res;
    }
    if (reply.status != 200) {
      // 404: no release (or a private repository); 403 / 429: rate limited.
      res.why = "HTTP " + std::to_string(reply.status);
      return res;
    }
    return EvaluateLatestRelease(reply.body, current_version, releases_page);
  } catch (const std::exception& e) {
    res.why = e.what();
    return res;
  }
}

}  // namespace fm4setup
