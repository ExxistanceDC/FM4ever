// FM4ever Setup: the update checker's core. One HTTPS GET of the project's latest release on
// GitHub (its public releases API: no account, no token, nothing sent beyond the request), its tag
// compared with FM4ever's own version. Nothing is downloaded here: setup downloads a new version only when the
// player presses Update (update_flow.h). Setup asks when the player said yes, or pressed Check now; the game asks
// once as it starts, under the same yes (launch_check.h).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

// --- HTTPS (Windows: WinHTTP, a system DLL; Linux: the system's libcurl, loaded at run time, curl_https.h;
// elsewhere a stub that reports "not available").
struct HttpsReply {
  bool ok = false;     // a reply arrived (any status)
  int status = 0;      // its HTTP status
  std::string body;    // at most the limit passed in
  std::string error;   // why there is no reply (offline, no such host, timeout, ...)
};

// Whether this build can make HTTPS requests at all, so check for a new version (Linux: when the
// system has libcurl; false on macOS for now).
bool HttpsAvailable();

// Whether setup can download and apply a new version itself, and update from a zip the player picked
// (Windows; Linux when the system's libcurl has the download's functions; without them Linux players open
// the new AppImage).
bool InAppUpdateAvailable();

// GET <url> (https:// only) with the system's certificates and proxy; each step (name lookup, connect,
// send, receive) gives up after timeout_ms. No cookies, no credentials. Sends User-Agent (GitHub's API
// requires one) and the Accept header given.
HttpsReply HttpsGet(const std::string& url, const std::string& user_agent, const std::string& accept,
                    int timeout_ms, size_t max_body = 2u << 20);

// --- Versions: dotted numbers ("0.4.10"), an optional leading "v" / "V". Anything else
// ("0.4.10-beta", "latest", "") is not a version.
bool ParseVersion(std::string_view text, std::vector<uint32_t>* parts);
// a vs b: -1 older, 0 the same (missing parts count as 0: 0.4 == 0.4.0), 1 newer. *ok false (and 0)
// when either is not a version.
int CompareVersions(std::string_view a, std::string_view b, bool* ok);

// --- GitHub's /releases/latest reply.
struct ReleaseAsset {
  std::string name;
  std::string url;    // browser_download_url
  uint64_t size = 0;  // what the reply says; only the signed list's size counts
};

struct LatestRelease {
  std::string tag;      // tag_name as given ("v0.4.11")
  std::string version;  // the tag without its "v" ("0.4.11")
  std::string page;     // html_url, the release's page
  bool draft = false;
  bool prerelease = false;
  std::vector<ReleaseAsset> assets;
  std::string assets_problem;  // why the assets can't be used: none listed, or one malformed. The rest still counts.
};
// False (and why) when the text isn't JSON, isn't an object or has no tag_name string. Trouble in the assets is
// not a failure: it goes in assets_problem.
bool ParseLatestRelease(std::string_view json, LatestRelease* out, std::string* why);

// The one repository releases come from, <host>/<owner>/<repository>, built in from FM4EVER_RELEASES_REPO in
// setup/CMakeLists.txt. No setting, environment variable, option or file replaces it.
std::string_view BuiltInReleasesRepo();

// One release carries both platforms' files: Windows' names as since 0.4.12 (older setups look for them),
// Linux's beside them. Inside either zip the list is FM4ever/release.json and .sig.
enum class ReleasePlatform { kWindows, kLinux };
#ifdef _WIN32
inline constexpr ReleasePlatform kThisReleasePlatform = ReleasePlatform::kWindows;
#else
inline constexpr ReleasePlatform kThisReleasePlatform = ReleasePlatform::kLinux;
#endif
struct ReleaseAssetNames {
  std::string zip;        // FM4ever-<version>.zip / FM4ever-<version>-linux.zip
  std::string list;       // release.json / release-linux.json
  std::string signature;  // release.json.sig / release-linux.json.sig
};
ReleaseAssetNames ReleaseAssetNamesFor(std::string_view version, ReleasePlatform platform = kThisReleasePlatform);

// The files of one version. Their addresses come from the reply, but only after AssetAddressProblem has held each to
// the repository above; nothing else in them is trusted, the signed list decides.
struct ReleaseAssets {
  std::string version, tag;
  ReleasePlatform platform = kThisReleasePlatform;  // whose names these are
  ReleaseAsset zip;        // ReleaseAssetNamesFor's
  ReleaseAsset list;
  ReleaseAsset signature;
  ReleaseAsset sums;       // SHA256SUMS, for people who check by hand; setup doesn't read it
  bool has_sums = false;
};
// False + why when a file is missing, named twice, or at an address outside the repository's downloads.
bool FindReleaseAssets(const LatestRelease& release, std::string_view version, std::string_view repo, ReleaseAssets& out, std::string* why,
                       ReleasePlatform platform = kThisReleasePlatform);

// What a check found.
struct UpdateCheckResult {
  enum class Kind {
    kNoAnswer,  // offline, timed out, refused, rate limited, 404, bad JSON, not a version: say nothing
    kUpToDate,  // the latest release is this version or older
    kNewer,     // a newer release exists
  } kind = Kind::kNoAnswer;
  std::string latest;  // kNewer / kUpToDate: the latest release's version ("0.4.11")
  std::string page;    // kNewer: the page to open (the release's own page when it lies under the
                       // configured releases page, else that page)
  std::string why;     // kNoAnswer: for the log only
  // kNewer: whether setup can apply it itself. If not, the notice and the page still work.
  bool can_update = false;
  std::string no_update_why;  // for the log
  ReleaseAssets assets;       // can_update: what DownloadRelease takes
};

// A reply's body judged against this version. A draft or prerelease, or an unparsable tag, is no answer.
// releases_page is the configured page ("https://github.com/<owner>/<repo>/releases"); the reply's
// html_url is used only when it starts with it. repo: only tests give another.
UpdateCheckResult EvaluateLatestRelease(std::string_view json, std::string_view current_version,
                                        const std::string& releases_page, std::string_view repo = BuiltInReleasesRepo(),
                                        ReleasePlatform platform = kThisReleasePlatform);

// The whole check: HttpsGet(api_url) then EvaluateLatestRelease. Never throws; any failure is kNoAnswer.
UpdateCheckResult CheckForUpdate(const std::string& api_url, const std::string& releases_page,
                                 std::string_view current_version, int timeout_ms);

}  // namespace fm4setup
