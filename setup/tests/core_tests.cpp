// FM4ever Setup: checks of the shared core against the project's own files.
//
//   fm4ever_setup_tests <repo root> <scratch folder>
//
// Reads content\inventory.json, data\dlc\, data\extracted\disc2\ and data\user-test\ (read only);
// writes only inside <scratch folder> (an install of two packages, compared byte for byte with the
// copies FM4ever.exe itself installed in data\user-test). Without the data folders those checks are
// skipped.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "fm4jobs.h"
#include "fm4setup/arcade.h"
#include "fm4setup/car_fixes.h"
#include "fm4setup/convert.h"
#include "fm4setup/curl_https.h"
#include "fm4setup/desktop_entry.h"
#include "fm4setup/dlss.h"
#include "fm4setup/dlss_import.h"
#include "fm4setup/fm4_files.h"
#include "fm4setup/game_code_stamp.h"
#include "fm4setup/game_language.h"
#include "fm4setup/music_folder.h"
#include "fm4setup/game_version.h"
#include "fm4setup/gamebuild.h"
#include "fm4setup/https_download.h"
#include "fm4setup/process.h"
#include "fm4setup/release_download.h"
#include "fm4setup/release_partial.h"
#include "fm4setup/release_update.h"
#include "fm4setup/sha256.h"
#include "fm4setup/install.h"
#include "fm4setup/inventory.h"
#include "fm4setup/jobs.h"
#include "fm4setup/json.h"
#include "fm4setup/pack_folder.h"
#include "fm4setup/packs_move.h"
#include "fm4setup/ports_record.h"
#include "fm4setup/program_copy.h"
#include "fm4setup/save360.h"
#include "fm4setup/save_restore.h"
#include "fm4setup/scan.h"
#include "fm4setup/sha1.h"
#include "fm4setup/signature.h"
#include "fm4setup/state.h"
#include "fm4setup/steam_shortcuts.h"
#include "fm4setup/stfs.h"
#include "fm4setup/studio_kit.h"
#include "fm4setup/uninstall.h"
#include "fm4setup/update_check.h"
#include "fm4setup/update_flow.h"
#include "fm4setup/xiso.h"
#include "fm4setup/zip.h"
#include "miniz.h"
#include "monocypher-ed25519.h"

#include <chrono>
#include <cstdlib>
#include <memory>
#include <regex>
#include <set>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace fm4setup;

static int g_failed = 0;

static std::string LowerAscii(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

static void Check(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failed;
}

// A made-up libcurl for CurlHttpsGet: records the options and hands out a canned reply; no network.
namespace fake_curl {
struct State {
  std::map<int, long> longs;
  std::map<int, std::string> strings;
  std::vector<std::string> headers;
  void* header_list = nullptr;
  void* write_data = nullptr;
  size_t (*write)(char*, size_t, size_t, void*) = nullptr;
  char* error_buffer = nullptr;
  bool old_libcurl = false;  // no CURLOPT_PROTOCOLS_STR (before 7.85)
  int perform_result = 0;
  std::string body;
  long status = 200;
  bool performed = false;
  int cleanups = 0, frees = 0;
};
static State* g_state = nullptr;
static int GlobalInit(long) { return 0; }
static void* EasyInit() { return g_state; }
static int EasySetopt(void*, int option, ...) {
  va_list ap;
  va_start(ap, option);
  int rc = 0;
  if (option >= 20000) {
    g_state->write = va_arg(ap, size_t (*)(char*, size_t, size_t, void*));
  } else if (option >= 10000) {
    void* p = va_arg(ap, void*);
    if (g_state->old_libcurl && (option == curl::kOptProtocolsStr || option == curl::kOptRedirProtocolsStr)) {
      rc = curl::kUnknownOption;
    } else if (option == curl::kOptWriteData) {
      g_state->write_data = p;
    } else if (option == curl::kOptErrorBuffer) {
      g_state->error_buffer = static_cast<char*>(p);
    } else if (option == curl::kOptHttpHeader) {
      g_state->header_list = p;
    } else {
      g_state->strings[option] = static_cast<const char*>(p);
    }
  } else {
    g_state->longs[option] = va_arg(ap, long);
  }
  va_end(ap);
  return rc;
}
static int EasyPerform(void*) {
  g_state->performed = true;
  if (g_state->perform_result) {
    if (g_state->error_buffer) std::strcpy(g_state->error_buffer, "Could not resolve host: api.example.invalid");
    return g_state->perform_result;
  }
  for (size_t at = 0; at < g_state->body.size(); at += 5) {  // in pieces, as a reply arrives
    const size_t n = std::min<size_t>(5, g_state->body.size() - at);
    if (g_state->write(g_state->body.data() + at, 1, n, g_state->write_data) != n) return curl::kWriteError;
  }
  return 0;
}
static int EasyGetinfo(void*, int info, ...) {
  va_list ap;
  va_start(ap, info);
  long* out = va_arg(ap, long*);
  va_end(ap);
  if (info != curl::kInfoResponseCode) return 1;
  *out = g_state->status;
  return 0;
}
static void EasyCleanup(void*) { ++g_state->cleanups; }
static const char* EasyStrerror(int code) { return code == curl::kWriteError ? "Failed writing received data" : "an error"; }
static void* SlistAppend(void*, const char* text) {
  g_state->headers.push_back(text);
  return &g_state->headers;
}
static void SlistFreeAll(void*) { ++g_state->frees; }
static CurlApi Api() {
  CurlApi a;
  a.global_init = &GlobalInit;
  a.easy_init = &EasyInit;
  a.easy_setopt = &EasySetopt;
  a.easy_perform = &EasyPerform;
  a.easy_getinfo = &EasyGetinfo;
  a.easy_cleanup = &EasyCleanup;
  a.easy_strerror = &EasyStrerror;
  a.slist_append = &SlistAppend;
  a.slist_free_all = &SlistFreeAll;
  return a;
}
}  // namespace fake_curl

static void CurlTransportTests() {
  using fake_curl::State;
  const CurlApi api = fake_curl::Api();
  const std::string url = "https://api.example.invalid/repos/o/r/releases/latest";
  const std::string accept = "application/vnd.github+json";
  {
    State s;
    fake_curl::g_state = &s;
    const HttpsReply r = CurlHttpsGet(api, "http://api.example.invalid/", "FM4ever-Setup", accept, 4000, 1000);
    Check(!r.ok && !r.error.empty() && !s.performed && s.cleanups == 0, "curl: http:// refused before anything is sent");
  }
  {
    State s;
    s.body = "{\"tag_name\":\"v0.7.1\"}";
    fake_curl::g_state = &s;
    const HttpsReply r = CurlHttpsGet(api, url, "FM4ever-Setup", accept, 4000, 1000);
    Check(r.ok && r.status == 200 && r.body == s.body && r.error.empty(), "curl: a reply's status and body");
    Check(s.strings[curl::kOptUrl] == url && s.strings[curl::kOptUserAgent] == "FM4ever-Setup",
          "curl: the address and User-Agent");
    Check(s.headers.size() == 1 && s.headers[0] == "Accept: " + accept && s.header_list, "curl: the Accept header");
    Check(s.strings[curl::kOptProtocolsStr] == "https" && s.strings[curl::kOptRedirProtocolsStr] == "https",
          "curl: https only, redirects too");
    Check(s.longs[curl::kOptConnectTimeoutMs] == 4000 && s.longs[curl::kOptLowSpeedTime] == 4 &&
              s.longs[curl::kOptLowSpeedLimit] == 1 && s.longs[curl::kOptTimeoutMs] == 16000,
          "curl: the steps' timeouts as WinHTTP's");
    Check(s.longs[curl::kOptNoSignal] == 1 && s.longs[curl::kOptFollowLocation] == 1, "curl: no signals; redirects followed");
    Check(s.cleanups == 1 && s.frees == 1, "curl: the handle and the header list released");
  }
  {
    State s;
    s.old_libcurl = true;
    s.status = 404;
    fake_curl::g_state = &s;
    const HttpsReply r = CurlHttpsGet(api, url, "FM4ever-Setup", accept, 4000, 1000);
    Check(r.ok && r.status == 404, "curl: a 404 is a reply (no release yet)");
    Check(s.longs[curl::kOptProtocols] == curl::kProtoHttps && s.longs[curl::kOptRedirProtocols] == curl::kProtoHttps,
          "curl: an older libcurl gets https only by its bit masks");
  }
  {
    State s;
    s.body = std::string(40, 'x');
    fake_curl::g_state = &s;
    const HttpsReply r = CurlHttpsGet(api, url, "FM4ever-Setup", accept, 4000, 32);
    Check(!r.ok && r.body.empty() && r.error.find("larger than 32") != std::string::npos && s.cleanups == 1,
          "curl: a reply over the limit is refused (" + r.error + ")");
  }
  {
    State s;
    s.perform_result = 6;  // CURLE_COULDNT_RESOLVE_HOST
    fake_curl::g_state = &s;
    const HttpsReply r = CurlHttpsGet(api, url, "FM4ever-Setup", accept, 4000, 1000);
    Check(!r.ok && r.status == 0 && r.error.find("resolve") != std::string::npos, "curl: offline is no reply (" + r.error + ")");
  }
  {
    CurlApi missing = api;
    missing.easy_perform = nullptr;
    const HttpsReply r = CurlHttpsGet(missing, url, "FM4ever-Setup", accept, 4000, 1000);
    Check(!r.ok && !r.error.empty(), "curl: a library without a function is no reply");
  }
  fake_curl::g_state = nullptr;
#ifdef _WIN32
  Check(InAppUpdateAvailable(), "update: Update now and UPDATE FROM A FILE on Windows");
#else
  // Linux: where the system's libcurl has the download's functions.
  const CurlApi* system_curl = LoadSystemCurl();
  Check(InAppUpdateAvailable() == (system_curl && system_curl->can_download()),
        std::string("update: Update now on Linux with libcurl's download functions (") + (InAppUpdateAvailable() ? "here: yes" : "here: no") + ")");
#endif
}

static std::vector<uint8_t> ReadAll(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Every file under a against b: same relative paths, sizes and SHA-1s.
static bool SameTree(const fs::path& a, const fs::path& b, std::string* why) {
  std::map<std::string, std::string> fa, fb;
  auto collect = [](const fs::path& root, std::map<std::string, std::string>& out) {
    for (const auto& e : fs::recursive_directory_iterator(root)) {
      if (!e.is_regular_file()) continue;
      std::vector<uint8_t> d = ReadAll(e.path());
      std::string rel = PathToUtf8(fs::relative(e.path(), root));
      for (char& c : rel) c = char(std::tolower(static_cast<unsigned char>(c)));
      out[rel] = ToHex(Sha1::Of(d.data(), d.size()));
    }
  };
  collect(a, fa);
  collect(b, fb);
  if (fa != fb) {
    *why = std::to_string(fa.size()) + " files vs " + std::to_string(fb.size());
    for (const auto& [k, v] : fa) {
      auto it = fb.find(k);
      if (it == fb.end() || it->second != v) {
        *why += "; first difference: " + k;
        break;
      }
    }
    return false;
  }
  *why = std::to_string(fa.size()) + " files";
  return true;
}

// ---- test files made here: a zip writer and a tiny XDVDFS image (no game data is committed) ----

struct ZipIn {
  std::string name;
  std::vector<uint8_t> data;
  uint16_t method = 8;  // 0 stored, 8 deflate; another number: stored data labelled with it
  int64_t crc = -1;     // >= 0: the CRC-32 the zip lists for it instead of its own (the arcade sets' tests:
                        // a chip known by its name and CRC-32 without any of its data)
  uint8_t made_on = 0;  // the high byte of "version made by"
  uint32_t attrs = 0;   // external attributes
};

static void Put16(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back(uint8_t(x));
  v.push_back(uint8_t(x >> 8));
}
static void Put32(std::vector<uint8_t>& v, uint32_t x) {
  Put16(v, x & 0xFFFF);
  Put16(v, x >> 16);
}
static void Put64(std::vector<uint8_t>& v, uint64_t x) {
  Put32(v, uint32_t(x));
  Put32(v, uint32_t(x >> 32));
}

// A zip (PKWARE APPNOTE); zip64 writes every entry with Zip64 extra fields and the Zip64 end
// records, as tools do for files over 4 GB.
static bool WriteZip(const fs::path& out, const std::vector<ZipIn>& items, bool zip64) {
  std::vector<uint8_t> z, cd;
  for (const ZipIn& it : items) {
    std::vector<uint8_t> body;
    if (it.method == 8) {
      size_t n = 0;
      void* p = tdefl_compress_mem_to_heap(it.data.data(), it.data.size(), &n, TDEFL_DEFAULT_MAX_PROBES);
      if (!p) return false;
      body.assign(static_cast<uint8_t*>(p), static_cast<uint8_t*>(p) + n);
      mz_free(p);
    } else {
      body = it.data;
    }
    const uint32_t crc = it.crc >= 0 ? uint32_t(it.crc) : uint32_t(mz_crc32(MZ_CRC32_INIT, it.data.data(), it.data.size()));
    const uint64_t local = z.size();
    std::vector<uint8_t> extra;
    if (zip64) {
      Put16(extra, 1);
      Put16(extra, 16);
      Put64(extra, it.data.size());
      Put64(extra, body.size());
    }
    Put32(z, 0x04034B50);
    Put16(z, zip64 ? 45 : 20);
    Put16(z, 0);
    Put16(z, it.method);
    Put32(z, 0);
    Put32(z, crc);
    Put32(z, zip64 ? 0xFFFFFFFF : uint32_t(body.size()));
    Put32(z, zip64 ? 0xFFFFFFFF : uint32_t(it.data.size()));
    Put16(z, uint32_t(it.name.size()));
    Put16(z, uint32_t(extra.size()));
    z.insert(z.end(), it.name.begin(), it.name.end());
    z.insert(z.end(), extra.begin(), extra.end());
    z.insert(z.end(), body.begin(), body.end());
    std::vector<uint8_t> cextra = extra;
    if (zip64) {
      cextra[2] = 24;
      Put64(cextra, local);
    }
    Put32(cd, 0x02014B50);
    Put16(cd, uint32_t(it.made_on) << 8 | 45);
    Put16(cd, zip64 ? 45 : 20);
    Put16(cd, 0);
    Put16(cd, it.method);
    Put32(cd, 0);
    Put32(cd, crc);
    Put32(cd, zip64 ? 0xFFFFFFFF : uint32_t(body.size()));
    Put32(cd, zip64 ? 0xFFFFFFFF : uint32_t(it.data.size()));
    Put16(cd, uint32_t(it.name.size()));
    Put16(cd, uint32_t(cextra.size()));
    Put16(cd, 0);
    Put16(cd, 0);
    Put16(cd, 0);
    Put32(cd, it.attrs);
    Put32(cd, zip64 ? 0xFFFFFFFF : uint32_t(local));
    cd.insert(cd.end(), it.name.begin(), it.name.end());
    cd.insert(cd.end(), cextra.begin(), cextra.end());
  }
  const uint64_t cd_at = z.size();
  z.insert(z.end(), cd.begin(), cd.end());
  if (zip64) {
    const uint64_t rec = z.size();
    Put32(z, 0x06064B50);
    Put64(z, 44);
    Put16(z, 45);
    Put16(z, 45);
    Put32(z, 0);
    Put32(z, 0);
    Put64(z, items.size());
    Put64(z, items.size());
    Put64(z, cd.size());
    Put64(z, cd_at);
    Put32(z, 0x07064B50);
    Put32(z, 0);
    Put64(z, rec);
    Put32(z, 1);
  }
  Put32(z, 0x06054B50);
  Put16(z, 0);
  Put16(z, 0);
  Put16(z, zip64 ? 0xFFFF : uint32_t(items.size()));
  Put16(z, zip64 ? 0xFFFF : uint32_t(items.size()));
  Put32(z, uint32_t(cd.size()));
  Put32(z, zip64 ? 0xFFFFFFFF : uint32_t(cd_at));
  Put16(z, 0);
  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(z.data()), std::streamsize(z.size()));
  return bool(f);
}

// A default.xex with only the execution info header (XEX2, optional header 0x00040006).
static std::vector<uint8_t> FakeXex(uint32_t media, uint8_t disc, uint8_t discs, uint32_t title = kTitleFm4,
                                    uint32_t version = 0, uint32_t regions = 0) {
  std::vector<uint8_t> x(0x1000, 0);
  auto be32 = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) x[at + i] = uint8_t(v >> (24 - 8 * i));
  };
  std::memcpy(x.data(), "XEX2", 4);
  be32(0x14, 1);
  be32(0x18, 0x00040006);
  be32(0x1C, 0x100);
  be32(0x100, media);
  be32(0x104, version);
  be32(0x10C, title);
  x[0x112] = disc;
  x[0x113] = discs;
  if (regions) {
    // the security info at 0x200, its game regions at +0x178
    be32(0x10, 0x200);
    be32(0x200 + 0x178, regions);
  }
  return x;
}

// An original-Xbox executable's first bytes: the XBE header's base and certificate addresses, the title id in it.
static std::vector<uint8_t> FakeXbe(uint32_t title) {
  std::vector<uint8_t> x(0x1000, 0);
  auto le32 = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) x[at + i] = uint8_t(v >> (8 * i));
  };
  std::memcpy(x.data(), "XBEH", 4);
  le32(0x104, 0x10000);
  le32(0x118, 0x10000 + 0x178);
  le32(0x178 + 8, title);
  return x;
}

// A tiny XDVDFS image (a plain XISO: partition at 0): the volume descriptor at sector 32, one table
// sector per folder (a chain of right links), then the files, each from a sector boundary.
static std::vector<uint8_t> MakeXiso(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) {
  constexpr size_t kSec = 2048;
  std::map<std::string, std::vector<std::string>> children;  // folder -> names (folders end in '/')
  for (const auto& [path, data] : files) {
    std::string dir;
    size_t at = 0;
    for (size_t slash; (slash = path.find('/', at)) != std::string::npos; at = slash + 1) {
      const std::string name = path.substr(at, slash - at);
      auto& c = children[dir];
      if (std::find(c.begin(), c.end(), name + "/") == c.end()) c.push_back(name + "/");
      dir = dir.empty() ? name : dir + "/" + name;
    }
    children[dir].push_back(path.substr(at));
    children.try_emplace(dir);
  }
  std::map<std::string, uint32_t> table_sector;
  uint32_t next = 33;
  for (const auto& [dir, names] : children) table_sector[dir] = next++;
  std::map<std::string, uint32_t> file_sector;
  for (const auto& [path, data] : files) {
    file_sector[path] = next;
    next += uint32_t((data.size() + kSec - 1) / kSec);
  }
  std::vector<uint8_t> img(size_t(next) * kSec, 0);
  auto le16 = [&](size_t at, uint32_t v) { img[at] = uint8_t(v); img[at + 1] = uint8_t(v >> 8); };
  auto le32 = [&](size_t at, uint32_t v) { le16(at, v & 0xFFFF); le16(at + 2, v >> 16); };
  std::map<std::string, uint32_t> table_size;
  for (const auto& [dir, names] : children) {
    const size_t base = size_t(table_sector[dir]) * kSec;
    std::fill(img.begin() + base, img.begin() + base + kSec, 0xFF);
    size_t off = 0;
    for (size_t i = 0; i < names.size(); ++i) {
      const bool is_dir = names[i].back() == '/';
      const std::string name = is_dir ? names[i].substr(0, names[i].size() - 1) : names[i];
      const std::string full = dir.empty() ? name : dir + "/" + name;
      const size_t len = (14 + name.size() + 3) / 4 * 4;
      le16(base + off, 0);
      le16(base + off + 2, i + 1 < names.size() ? uint32_t((off + len) / 4) : 0);
      if (is_dir) {
        le32(base + off + 4, table_sector[full]);
        le32(base + off + 8, 0);  // filled below
      } else {
        le32(base + off + 4, file_sector[full]);
        for (const auto& [p, d] : files) {
          if (p == full) le32(base + off + 8, uint32_t(d.size()));
        }
      }
      img[base + off + 12] = is_dir ? 0x10 : 0x20;
      img[base + off + 13] = uint8_t(name.size());
      std::memcpy(&img[base + off + 14], name.data(), name.size());
      for (size_t k = 14 + name.size(); k < len; ++k) img[base + off + k] = 0;
      off += len;
    }
    table_size[dir] = uint32_t(off);
  }
  // Folder entries' sizes: their tables' sizes.
  for (const auto& [dir, names] : children) {
    const size_t base = size_t(table_sector[dir]) * kSec;
    size_t off = 0;
    for (const std::string& n : names) {
      const bool is_dir = n.back() == '/';
      const std::string name = is_dir ? n.substr(0, n.size() - 1) : n;
      if (is_dir) le32(base + off + 8, table_size[dir.empty() ? name : dir + "/" + name]);
      off += (14 + name.size() + 3) / 4 * 4;
    }
  }
  const size_t vd = 32 * kSec;
  std::memcpy(&img[vd], "MICROSOFT*XBOX*MEDIA", 20);
  le32(vd + 20, table_sector[""]);
  le32(vd + 24, table_size[""]);
  std::memcpy(&img[vd + 0x7EC], "MICROSOFT*XBOX*MEDIA", 20);
  for (const auto& [path, data] : files) std::memcpy(&img[size_t(file_sector[path]) * kSec], data.data(), data.size());
  return img;
}

// --measure: timings on real zips (the player's FM3 downloads; read only).
//   fm4ever_setup_tests --measure <repo> scan <path>        scan as setup does (zipped images by CRC)
//   fm4ever_setup_tests --measure <repo> scan-read <path>   the same, every zipped image read through
//   fm4ever_setup_tests --measure <repo> hash <zip>         inflate the largest entry: SHA-1, CRC-32
//   fm4ever_setup_tests --measure <repo> save-import <pick> <content root> <fm4.user.toml> [name]
//                                                           the save import as setup's save page does it
//   fm4ever_setup_tests --measure <repo> game-code <install> <game folder>
//                                                           the game code built in <install>/gamebuild/work as setup
//                                                           builds it, with its clean retry
static int MeasureGameCode(const fs::path& install, const fs::path& game);
static int Measure(int argc, char** argv) {
  const fs::path repo = PathFromUtf8(argv[2]);
  const std::string what = argv[3];
  const fs::path path = PathFromUtf8(argv[4]);
  if (what == "game-code" && argc >= 6) return MeasureGameCode(path, PathFromUtf8(argv[5]));
  Inventory inv;
  std::string err;
  if (!LoadInventory(repo / "content" / "inventory.json", inv, &err)) {
    std::printf("inventory: %s\n", err.c_str());
    return 1;
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto secs = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  if (what == "scan" || what == "scan-read") {
    if (what == "scan-read") {
      for (InventorySource& s : inv.sources) s.crc32 = 0;
    }
    ScanResult scan;
    ScanPaths({path}, inv, scan, nullptr, {});
    for (const FoundFile& f : scan.files) {
      // an update of a row's game setup can't use: older, or another edition's
      const std::string unusable = f.update_row.empty() ? std::string()
                                   : (f.update_older ? "  an older update for " : "  another edition's update, not ") + f.update_row;
      std::printf("  %-14s %-12s %s %s%s%s%s\n", f.source_id.empty() ? "-" : f.source_id.c_str(),
                  f.kind == FoundKind::kDiscImage ? "disc image" : f.kind == FoundKind::kKnownPackage ? "package"
                  : f.kind == FoundKind::kSave ? "save" : f.kind == FoundKind::kTitleUpdate ? "update" : "other",
                  PathToUtf8(f.path.filename()).c_str(), f.member.empty() ? "" : ("! " + f.member).c_str(),
                  f.in_image ? " (in the image)" : "", f.note.empty() ? "" : ("  " + f.note).c_str(), unusable.c_str());
    }
    std::printf("%s: %zu found, %.1f s\n", what.c_str(), scan.files.size(), secs());
    // the title update rows as ComputeState sees them, in an empty install
    Layout none;
    none.paths.user = path / "no-such-install";
    const ContentState st = ComputeState(inv, none, scan);
    for (const SourceState& ss : st.sources) {
      if (ss.src->kind != "title_update") continue;
      std::printf("  row %-8s %s%s%s\n", ss.src->id.c_str(), ss.found.empty() ? "not found" : "found",
                  ss.older_update ? ", an older update found" : "",
                  ss.other_edition_update ? ", another edition's update found" : "");
    }
    return 0;
  }
  if (what == "install" && argc >= 6) {
    // Everything of FM4 the path holds, installed into the scratch folder argv[5] (game, update, user).
    const fs::path to = PathFromUtf8(argv[5]);
    Layout layout;
    layout.paths.game = to / "game";
    layout.paths.update = to / "update";
    layout.paths.user = to / "user";
    std::error_code ec;
    for (const fs::path& p : {layout.paths.game, layout.paths.update, layout.paths.user}) fs::remove_all(p, ec);
    ScanResult scan;
    ScanPaths({path}, inv, scan, nullptr, {});
    std::printf("scan: %zu found, %.1f s\n", scan.files.size(), secs());
    std::vector<InstallItem> items = PlanInstall(ComputeState(inv, layout, scan));
    if (!PrepareInstall(items, &err)) {
      std::printf("prepare: %s\n", err.c_str());
      return 1;
    }
    std::atomic<bool> cancel{false};
    size_t last = ~size_t(0);
    InstallOutcome out = InstallPackages(items, layout, cancel, [&](const InstallProgress& p) {
      if (p.index != last && p.index < items.size()) {
        last = p.index;
        std::printf("  %.1f s: %s (%s)\n", secs(), items[p.index].display_name.c_str(), p.phase.c_str());
      }
    });
    std::printf("install: %zu of %zu, %s, %.1f s\n", out.installed, items.size(),
                out.status == InstallStatus::kDone ? "done" : out.error.c_str(), secs());
    if (argc >= 7) {
      // The game folder against an extracted copy (data\extracted\disc1, which also holds the update's
      // .xexp files: compared without them when no update was installed).
      std::string why;
      const bool same = SameTree(layout.paths.game, PathFromUtf8(argv[6]), &why);
      std::printf("game folder vs %s: %s, %s\n", argv[6], same ? "same" : "DIFFERENT", why.c_str());
    }
    return out.status == InstallStatus::kDone ? 0 : 1;
  }
  if (what == "convert-plan" && argc >= 8) {
    // The cars setup would convert from these sources (argv[4], ';'-separated folders) into an install
    // whose game, update and user folders are argv[5..7]; writes the converter's sources.json to argv[8].
    Layout layout;
    layout.paths.game = PathFromUtf8(argv[5]);
    layout.paths.update = PathFromUtf8(argv[6]);
    layout.paths.user = PathFromUtf8(argv[7]);
    std::vector<fs::path> roots;
    std::string list = argv[4];
    for (size_t at = 0; at <= list.size();) {
      const size_t semi = list.find(';', at);
      const std::string one = list.substr(at, semi == std::string::npos ? std::string::npos : semi - at);
      if (!one.empty()) roots.push_back(PathFromUtf8(one));
      if (semi == std::string::npos) break;
      at = semi + 1;
    }
    ScanResult scan;
    ScanPaths(roots, inv, scan, nullptr, {});
    ContentState st = ComputeState(inv, layout, scan);
    ConvertPlan plan = PlanConversion(inv, st, {});
    std::printf("scan %.1f s: %zu found; %zu cars to convert (games:", secs(), scan.files.size(), plan.cars.size());
    for (const std::string& g : plan.games) std::printf(" %s", g.c_str());
    std::printf("), staging about %.1f GB, installed about %.1f GB\n", double(plan.stage_bytes) / 1e9,
                double(plan.install_bytes) / 1e9);
    if (argc >= 9) {
      std::ofstream(PathFromUtf8(argv[8]), std::ios::binary) << ConvertSourcesJson(inv, st, layout, plan);
      std::printf("sources: %s\n", argv[8]);
    }
    return 0;
  }
  if (what == "save-import" && argc >= 7) {
    // The save a pick holds (a 360 package or a Xenia folder, as setup's scan finds it) imported as setup's save
    // page does into the content root argv[5], "play as" written to the fm4.user.toml argv[6]; argv[7]: the name for
    // a save without one (the end-to-end test; never point it at a player's own folders).
    ScanResult scan;
    ScanPaths({path}, inv, scan, nullptr, {});
    const FoundFile* found = nullptr;
    for (const FoundFile& f : scan.files) {
      if (f.kind == FoundKind::kSave && !found) found = &f;
    }
    if (!found) {
      std::printf("no save found in %s\n", PathToUtf8(path).c_str());
      return 1;
    }
    SaveInfo s;
    if (!InspectSave(found->path, s, &err)) {
      std::printf("inspect: %s\n", err.c_str());
      return 1;
    }
    std::printf("save: %s (%s), profile id %016llX, gamertag '%s', %llu bytes\n", PathToUtf8(s.package).c_str(),
                s.unpacked ? "Xenia folder" : "Xbox 360 package", static_cast<unsigned long long>(s.xuid), s.gamertag.c_str(),
                static_cast<unsigned long long>(s.bytes));
    if (s.gamertag.empty() && argc >= 8) s.gamertag = argv[7];
    if (s.gamertag.empty()) {
      std::printf("the save has no profile name: pass one\n");
      return 1;
    }
    Layout layout;
    layout.paths.user = PathFromUtf8(argv[5]);
    if (!ImportSave(s, layout, &err) || !SetPlayProfile(PathFromUtf8(argv[6]), s.xuid, s.gamertag, &err)) {
      std::printf("import: %s\n", err.c_str());
      return 1;
    }
    std::printf("imported to %s as '%s', %.1f s\n", PathToUtf8(SaveFolder(layout, s)).c_str(), s.gamertag.c_str(), secs());
    return 0;
  }
  if (what == "extract" && argc >= 6) {
    // A zipped image's files to argv[5]: the folder pass, then the files, with the rewinds counted.
    std::vector<ZipEntry> entries;
    if (!ReadZipDirectory(path, entries, &err) || entries.empty()) return 1;
    const ZipEntry& e = *std::max_element(entries.begin(), entries.end(),
                                          [](const ZipEntry& a, const ZipEntry& b) { return a.size < b.size; });
    auto reader = std::make_unique<ZipEntryReader>();
    ZipEntryReader* r = reader.get();
    if (!r->Open(path, e, &err)) return 1;
    XisoImage image;
    const bool opened = image.Open(std::move(reader), path, &err);
    std::printf("folders: %s, %zu entries, at %.2f GB, %u rewinds, %.1f s\n", opened ? "ok" : err.c_str(),
                image.entries().size(), double(r->position()) / 1e9, r->rewinds(), secs());
    std::error_code ec;
    fs::remove_all(PathFromUtf8(argv[5]), ec);
    const bool ok = opened && image.ExtractAll(PathFromUtf8(argv[5]), {}, &err);
    std::printf("files: %s, at %.2f GB, %u rewinds, %.1f s\n", ok ? "ok" : err.c_str(), double(r->position()) / 1e9,
                r->rewinds(), secs());
    fs::remove_all(PathFromUtf8(argv[5]), ec);
    return ok ? 0 : 1;
  }
  if (what == "hash") {
    std::vector<ZipEntry> entries;
    if (!ReadZipDirectory(path, entries, &err) || entries.empty()) {
      std::printf("zip: %s\n", err.c_str());
      return 1;
    }
    const ZipEntry& e = *std::max_element(entries.begin(), entries.end(),
                                          [](const ZipEntry& a, const ZipEntry& b) { return a.size < b.size; });
    ZipEntryReader r;
    r.HashAll(true);
    r.OnProgress([&](uint64_t n) {
      if ((n >> 30) != ((n - (16u << 20)) >> 30)) std::printf("    %.1f GB, %.0f s\n", double(n) / 1e9, secs());
    });
    const bool ok = r.Open(path, e, &err) && r.Finish(&err);
    const std::string sha = ok ? r.Sha1Hex() : std::string();
    std::string known = "not in the inventory";
    for (const InventorySource& s : inv.sources) {
      if (!sha.empty() && s.sha1 == sha) known = "= " + s.id;
    }
    std::printf("%s: %s, %llu bytes, crc %08x, sha1 %s (%s), %.1f s (%.0f MB/s)\n", e.name.c_str(),
                ok ? "ok" : err.c_str(), static_cast<unsigned long long>(e.size), e.crc32, sha.c_str(), known.c_str(),
                secs(), double(e.size) / 1e6 / secs());
    return ok ? 0 : 1;
  }
  return 2;
}

static const char* VerdictName(DlssVerdict v) {
  switch (v) {
    case DlssVerdict::kOk: return "ok";
    case DlssVerdict::kUnverified: return "unverified";
    case DlssVerdict::kMissing: return "missing";
    case DlssVerdict::kTooBig: return "too big";
    case DlssVerdict::kNotDll: return "not a 64-bit DLL";
    case DlssVerdict::kOtherDlss: return "another DLSS library";
    case DlssVerdict::kNotDlss: return "not DLSS";
    case DlssVerdict::kNotSigned: return "not NVIDIA-signed";
  }
  return "?";
}

// The DLSS line: the names table both the game and setup use, the folder, the checks on
// fixtures (the SDK's own DLL in Tools\dlss read only; copies of it, a tampered one and one renamed as
// frame generation's; Windows' own DLLs; a text file) and the copy / removal, all in `scratch`.
static void DlssTests(const fs::path& repo, const fs::path& scratch) {
  const std::pair<const char*, const char*> names[] = {
      {"2.2.1", "NVIDIA DLSS 2"},       {"2.4.0", "NVIDIA DLSS 2"},     {"2.5.1", "NVIDIA DLSS 2"},
      {"3.1.30", "NVIDIA DLSS 3"},      {"3.4.0", "NVIDIA DLSS 3"},     {"3.5.0", "NVIDIA DLSS 3.5"},
      {"3.5.10", "NVIDIA DLSS 3.5"},    {"3.6.0", "NVIDIA DLSS 3.5"},   {"3.7.20", "NVIDIA DLSS 3.7"},
      {"3.8.10", "NVIDIA DLSS 3.8.10"}, {"310.0.0", "NVIDIA DLSS 4"},   {"310.1.0", "NVIDIA DLSS 4"},
      {"310.4.0", "NVIDIA DLSS 4"},     {"310.5.0", "NVIDIA DLSS 4.5"}, {"310.9.1", "NVIDIA DLSS 4.5"},
      {"310.9.16", "NVIDIA DLSS 4.5"},  {"311.0.0", "NVIDIA DLSS 311.0.0"},
      {"4.0.1", "NVIDIA DLSS 4.0.1"},   {"1.0.13", "NVIDIA DLSS 1.0.13"}, {"", "NVIDIA DLSS"},
  };
  int wrong = 0;
  for (const auto& [version, label] : names) {
    if (DlssLabel(version) != label) {
      ++wrong;
      std::printf("      %s -> %s (expected %s)\n", version, DlssLabel(version).c_str(), label);
    }
  }
  Check(wrong == 0, "dlss: menu names for " + std::to_string(std::size(names)) + " versions");
  const DlssVersion v = ParseDlssVersion("310.9.16");
  Check(v.ok() && v.major == 310 && v.minor == 9 && v.build == 16 && !ParseDlssVersion("x.1").ok() &&
            !ParseDlssVersion("310").ok() && ParseDlssVersion("3.7").ok(),
        "dlss: versions parsed");

  std::error_code ec;
  const fs::path base = scratch / "dlss";
  fs::remove_all(base, ec);
  fs::create_directories(base / "exe", ec);
  // The folder: the data root's dlss\ (portable: beside the exe), or the setting.
  Check(DlssFolder(base / "exe") == DefaultInstallPaths(base / "exe").data_root / "dlss" &&
            DlssFolder(base / "exe", "mine") == (base / "exe" / "mine").lexically_normal() &&
            DlssFolder(base / "exe", PathToUtf8(base / "elsewhere")) == (base / "elsewhere").lexically_normal(),
        "dlss: folder, normal install and the setting");
  std::ofstream(base / "exe" / kPortableMarker) << "portable\n";
  Check(DlssFolder(base / "exe") == base / "exe" / "dlss", "dlss: folder, portable install");

#ifdef _WIN32
  const fs::path sdk = repo / "Tools" / "dlss" / "lib" / "Windows_x86_64" / "rel" / "nvngx_dlss.dll";
  if (fs::exists(sdk, ec)) {
    const DlssFileCheck c = CheckDlssFile(sdk);
    Check(c.verdict == DlssVerdict::kOk && c.version == "310.9.1" && c.label == "NVIDIA DLSS 4.5",
          std::string("dlss: the SDK's DLL passes: ") + VerdictName(c.verdict) + ", " + c.label + " (" + c.detail + ")");
    // A copy named as frame generation's, and one with a byte changed (its signature then fails).
    fs::copy_file(sdk, base / "nvngx_dlssg.dll", fs::copy_options::overwrite_existing, ec);
    Check(CheckDlssFile(base / "nvngx_dlssg.dll").verdict == DlssVerdict::kOtherDlss,
          "dlss: frame generation's file name refused");
    const fs::path tampered = base / "tampered" / "nvngx_dlss.dll";
    fs::create_directories(tampered.parent_path(), ec);
    fs::copy_file(sdk, tampered, fs::copy_options::overwrite_existing, ec);
    {
      std::fstream f(tampered, std::ios::binary | std::ios::in | std::ios::out);
      const std::streamoff at = std::streamoff(fs::file_size(tampered, ec) / 2);
      f.seekg(at);
      char b = 0;
      f.read(&b, 1);
      b = char(b ^ 0x5A);
      f.seekp(at);
      f.write(&b, 1);
    }
    const DlssFileCheck t = CheckDlssFile(tampered);
    Check(t.verdict == DlssVerdict::kNotSigned && !t.problem.empty(),
          std::string("dlss: a changed copy refused: ") + VerdictName(t.verdict) + " (" + t.detail + ")");
    // Copied in through a temporary name, replaced, removed.
    const fs::path folder = base / "data" / "dlss";
    std::string error;
    const bool first = ImportDlssFile(sdk, folder, &error);
    const bool again = ImportDlssFile(sdk, folder, &error);
    Check(first && again && fs::file_size(folder / kDlssFileName, ec) == fs::file_size(sdk, ec) &&
              !fs::exists(folder / "nvngx_dlss.dll.part", ec),
          "dlss: imported and replaced " + error);
    Check(CheckDlssFile(folder / kDlssFileName).verdict == DlssVerdict::kOk, "dlss: the imported copy passes");
#ifdef _WIN32
    {
      // Loaded by a running FM4ever (here: by this test): refused,
      // said plainly (while the development game had it loaded).
      HMODULE held = LoadLibraryExW((folder / kDlssFileName).c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
      std::string busy;
      const bool removed = RemoveDlssFile(folder, &busy);
      if (held) FreeLibrary(held);
      Check(held && !removed && busy.find("FM4ever is using it") != std::string::npos,
            "dlss: a loaded file isn't removed, and the message says why (" + busy + ")");
    }
#endif
    Check(RemoveDlssFile(folder, &error) && !fs::exists(folder, ec), "dlss: removed, its folder too " + error);
    Check(fs::exists(sdk, ec), "dlss: the picked file stays where it was");
  } else {
    std::printf("skip  dlss: no SDK DLL at %s\n", PathToUtf8(sdk).c_str());
  }
  // Windows' own DLLs: signed by Microsoft (kernel32's signature is in the system catalog), not DLSS;
  // a 32-bit one.
  wchar_t windir[MAX_PATH] = {};
  GetWindowsDirectoryW(windir, MAX_PATH);
  const DlssFileCheck k = CheckDlssFile(fs::path(windir) / "System32" / "kernel32.dll");
  Check(k.verdict == DlssVerdict::kNotDlss && !k.problem.empty(),
        std::string("dlss: Windows' kernel32.dll refused: ") + VerdictName(k.verdict));
  fs::copy_file(fs::path(windir) / "System32" / "version.dll", base / "nvngx_dlss.dll", fs::copy_options::overwrite_existing, ec);
  Check(CheckDlssFile(base / "nvngx_dlss.dll").verdict == DlssVerdict::kNotDlss,
        "dlss: Windows' version.dll renamed nvngx_dlss.dll refused");
  if (fs::exists(fs::path(windir) / "SysWOW64" / "kernel32.dll", ec)) {
    Check(CheckDlssFile(fs::path(windir) / "SysWOW64" / "kernel32.dll").verdict == DlssVerdict::kNotDll,
          "dlss: a 32-bit DLL refused");
  }
#endif
  std::ofstream(base / "text.dll") << "not a DLL at all\n";
  Check(CheckDlssFile(base / "text.dll").verdict == DlssVerdict::kNotDll, "dlss: a text file refused");
  Check(CheckDlssFile(base / "none.dll").verdict == DlssVerdict::kMissing, "dlss: a missing file");

  // Linux's DLSS library: its version from its name, the checks and the copy (on every system).
  Check(DlssLinuxVersion("libnvidia-ngx-dlss.so.310.9.1") == "310.9.1" &&
            DlssLinuxVersion("libnvidia-ngx-dlss.so.3.7.20") == "3.7.20" &&
            DlssLinuxVersion("libnvidia-ngx-dlssg.so.310.9.1").empty() &&
            DlssLinuxVersion("libnvidia-ngx-dlss.so").empty() && DlssLinuxVersion("libnvidia-ngx-dlss.so.310").empty() &&
            DlssLinuxVersion("libnvidia-ngx-dlss.so.310.9.1.part").empty() &&
            DlssLinuxVersion("libnvidia-ngx-dlss.so.310..1").empty(),
        "dlss linux: versions from file names");
  {
    const fs::path lx = base / "linux";
    fs::create_directories(lx, ec);
    // A made-up ELF header of a 64-bit x86-64 shared object (the checks read the header only).
    auto elf = [&](const fs::path& p, uint16_t type, uint16_t machine) {
      unsigned char h[64] = {0x7F, 'E', 'L', 'F', 2, 1, 1};
      h[16] = uint8_t(type), h[17] = uint8_t(type >> 8), h[18] = uint8_t(machine), h[19] = uint8_t(machine >> 8);
      std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(h), sizeof(h));
    };
    elf(lx / "libnvidia-ngx-dlss.so.310.5.3", 3, 62);
    elf(lx / "libnvidia-ngx-dlssg.so.310.9.1", 3, 62);
    elf(lx / "libnvidia-ngx-dlss.so", 3, 62);
    elf(lx / "libnvidia-ngx-dlss.so.310.9.2", 3, 183);  // aarch64
    std::ofstream(lx / "libnvidia-ngx-dlss.so.1.2.3") << "not a library\n";
    const DlssFileCheck ok = CheckDlssLinuxFile(lx / "libnvidia-ngx-dlss.so.310.5.3");
    Check(ok.verdict == DlssVerdict::kOk && ok.version == "310.5.3" && ok.label == "NVIDIA DLSS 4.5",
          std::string("dlss linux: a library by NVIDIA's name passes: ") + VerdictName(ok.verdict) + " " + ok.label);
    Check(CheckDlssLinuxFile(lx / "libnvidia-ngx-dlssg.so.310.9.1").verdict == DlssVerdict::kOtherDlss,
          "dlss linux: frame generation's library refused");
    Check(CheckDlssLinuxFile(lx / "libnvidia-ngx-dlss.so").verdict == DlssVerdict::kNotDlss,
          "dlss linux: a name without its version refused");
    Check(CheckDlssLinuxFile(lx / "libnvidia-ngx-dlss.so.310.9.2").verdict == DlssVerdict::kNotDll,
          "dlss linux: an ARM library refused");
    Check(CheckDlssLinuxFile(lx / "libnvidia-ngx-dlss.so.1.2.3").verdict == DlssVerdict::kNotDll,
          "dlss linux: a text file refused");
    // Into the folder under its own name; a newer one replaces it; removed.
    const fs::path folder = lx / "data" / "dlss";
    std::string error;
    elf(lx / "libnvidia-ngx-dlss.so.310.9.16", 3, 62);
    const bool first = ImportDlssLinuxFile(lx / "libnvidia-ngx-dlss.so.310.5.3", folder, &error);
    std::string found_version;
    const fs::path found = DlssLinuxLibrary(folder, &found_version);
    Check(first && found.filename() == "libnvidia-ngx-dlss.so.310.5.3" && found_version == "310.5.3",
          "dlss linux: imported under its own name " + error);
    const bool second = ImportDlssLinuxFile(lx / "libnvidia-ngx-dlss.so.310.9.16", folder, &error);
    int libraries = 0;
    for (const auto& e : fs::directory_iterator(folder, ec)) libraries += !DlssLinuxVersion(PathToUtf8(e.path().filename())).empty();
    Check(second && libraries == 1 && DlssLinuxLibrary(folder).filename() == "libnvidia-ngx-dlss.so.310.9.16" &&
              !fs::exists(folder / "libnvidia-ngx-dlss.so.310.9.16.part", ec),
          "dlss linux: a newer one replaces the older (" + std::to_string(libraries) + " in the folder) " + error);
    Check(!ImportDlssLinuxFile(lx / "libnvidia-ngx-dlss.so", folder, &error), "dlss linux: a file without its version isn't copied");
    std::ofstream(folder / "keep.txt") << "not ours\n";
    Check(RemoveDlssLinuxFiles(folder, &error) && DlssLinuxLibrary(folder).empty() && fs::exists(folder / "keep.txt", ec),
          "dlss linux: removed, nothing else in the folder touched " + error);
    // The page's own way in, CheckDlssFile and the rest of its path, as on Linux (the DLL check came first there,
    // so no library was ever accepted; the checks above call the Linux forms and missed it).
    {
      constexpr DlssSystem kLinux = DlssSystem::kLinux;
      const DlssFileCheck yes = CheckDlssFile(lx / "libnvidia-ngx-dlss.so.310.5.3", kLinux);
      Check(yes.verdict == DlssVerdict::kOk && yes.version == "310.5.3" && yes.problem.empty(),
            std::string("dlss linux: CheckDlssFile takes a library: ") + VerdictName(yes.verdict) + " " + yes.problem);
      // A Windows DLL by its headers (MZ, PE, x64, a DLL), under NVIDIA's name for Windows.
      {
        std::string dll(256, '\0');
        dll[0] = 'M', dll[1] = 'Z', dll[0x3C] = char(0x80), dll[0x80] = 'P', dll[0x81] = 'E';
        dll[0x84] = 0x64, dll[0x85] = char(0x86), dll[0x97] = 0x20;
        std::ofstream(lx / "nvngx_dlss.dll", std::ios::binary).write(dll.data(), std::streamsize(dll.size()));
      }
      // Every refusal in Linux's own words.
      int linux_words = 0;
      for (const char* name : {"nvngx_dlss.dll", "libnvidia-ngx-dlss.so.1.2.3", "libnvidia-ngx-dlss.so.310.9.2",
                               "libnvidia-ngx-dlssg.so.310.9.1", "libnvidia-ngx-dlss.so", "none.so"}) {
        const DlssFileCheck no = CheckDlssFile(lx / name, kLinux);
        linux_words += !no.usable() && !no.problem.empty() && no.problem.find("Windows") == std::string::npos &&
                       no.problem.find(".dll") == std::string::npos;
      }
      Check(linux_words == 6, "dlss linux: CheckDlssFile refuses the rest without a word about Windows (" +
                                  std::to_string(linux_words) + " of 6)");
      Check(CheckDlssFile(lx / "nvngx_dlss.dll", kLinux).verdict == DlssVerdict::kNotDll &&
                CheckDlssFile(lx / "nvngx_dlss.dll", DlssSystem::kOther).verdict == DlssVerdict::kNotDll,
            "dlss linux: a Windows DLL refused");
#if defined(__linux__)
      Check(CheckDlssFile(lx / "libnvidia-ngx-dlss.so.310.5.3").usable(), "dlss linux: and without being told the system");
#elif defined(_WIN32)
      Check(CheckDlssFile(lx / "libnvidia-ngx-dlss.so.310.5.3").verdict == DlssVerdict::kNotDll,
            "dlss: a Linux library refused on Windows");
#endif
      const fs::path into = lx / "page" / "dlss";
      std::string why;
      const bool in = ImportDlssFile(lx / "libnvidia-ngx-dlss.so.310.5.3", into, &why, kLinux);
      const fs::path there = InstalledDlssFile(into, kLinux);
      Check(in && there == into / "libnvidia-ngx-dlss.so.310.5.3" && there == DlssLinuxLibrary(into) &&
                CheckDlssFile(there, kLinux).usable(),
            "dlss linux: the page's copy is the file the game looks for " + why);
#ifndef _WIN32
      const fs::perms mode = fs::status(there, ec).permissions();
      Check((mode & fs::perms::owner_read) != fs::perms::none && (mode & fs::perms::owner_exec) != fs::perms::none,
            "dlss linux: the copy can be read and run");
#endif
      Check(RemoveDlssFile(into, &why, kLinux) && !fs::exists(into, ec), "dlss linux: the page's Remove " + why);
    }
    // NVIDIA's own, when Tools\dlss has it (bootstrap\toolchain.json "dlss").
    const fs::path nvidia = repo / "Tools" / "dlss" / "lib" / "Linux_x86_64" / "rel" / "libnvidia-ngx-dlss.so.310.9.1";
    if (fs::exists(nvidia, ec)) {
      const DlssFileCheck n = CheckDlssLinuxFile(nvidia);
      Check(n.verdict == DlssVerdict::kOk && n.version == "310.9.1" && n.label == "NVIDIA DLSS 4.5",
            std::string("dlss linux: NVIDIA's library passes: ") + VerdictName(n.verdict) + " (" + n.detail + ")");
    } else {
      std::printf("skip  dlss linux: no NVIDIA library at %s\n", PathToUtf8(nvidia).c_str());
    }
  }

  // Frame generation's pair: both needed, both DLLs, NVIDIA's, the plugin of Streamline 2.14.
  {
    const fs::path fg = base / "fg";
    fs::create_directories(fg, ec);
    Check(CheckDlssgFiles(fg / kDlssgPluginName).verdict == DlssVerdict::kMissing, "dlssg: nothing there");
    std::ofstream(fg / kDlssgPluginName) << "not a DLL at all\n";
    Check(CheckDlssgFiles(fg / kDlssgPluginName).verdict == DlssVerdict::kMissing, "dlssg: the model missing");
    std::ofstream(fg / kDlssgModelName) << "not a DLL at all\n";
    Check(CheckDlssgFiles(fg / kDlssgModelName).verdict == DlssVerdict::kNotDll, "dlssg: text files refused");
#ifdef _WIN32
    fs::copy_file(fs::path(windir) / "System32" / "version.dll", fg / kDlssgPluginName,
                  fs::copy_options::overwrite_existing, ec);
    fs::copy_file(fs::path(windir) / "System32" / "version.dll", fg / kDlssgModelName,
                  fs::copy_options::overwrite_existing, ec);
    const DlssgFilesCheck w = CheckDlssgFiles(fg / kDlssgPluginName);
    Check(w.verdict == DlssVerdict::kNotDlss && !w.problem.empty(),
          std::string("dlssg: Windows' DLLs renamed refused: ") + VerdictName(w.verdict));
    // NVIDIA's own pair, when this PC has one (the bin\x64 folder of the Streamline 2.14 download).
    char* given = nullptr;
    size_t given_n = 0;
    _dupenv_s(&given, &given_n, "FM4_TEST_DLSSG_DIR");
    const fs::path nvidia = given ? PathFromUtf8(given) : fs::path();
    free(given);
    if (!nvidia.empty() && fs::exists(nvidia / kDlssgPluginName, ec)) {
      const DlssgFilesCheck n = CheckDlssgFiles(nvidia / kDlssgPluginName);
      Check(n.verdict == DlssVerdict::kOk && n.plugin_version.rfind("2.14.", 0) == 0,
            std::string("dlssg: NVIDIA's pair passes: ") + VerdictName(n.verdict) + " (" + n.detail + ")");
      const fs::path folder = base / "data" / "dlss";
      std::string error;
      Check(ImportDlssgFiles(nvidia / kDlssgModelName, folder, &error) &&
                CheckDlssgFiles(folder / kDlssgPluginName).verdict == DlssVerdict::kOk,
            "dlssg: imported " + error);
      Check(RemoveDlssgFiles(folder, &error) && !fs::exists(folder, ec), "dlssg: removed, the folder too " + error);
    } else {
      std::printf("skip  dlssg: FM4_TEST_DLSSG_DIR names no folder with NVIDIA's pair\n");
    }
#endif
  }

  // The uninstaller: a portable install's dlss\ goes with FM4ever's files, not left as someone else's.
  fs::create_directories(base / "exe" / "dlss", ec);
  std::ofstream(base / "exe" / "dlss" / "nvngx_dlss.dll") << "x";
  const UninstallPlan plan = PlanUninstall(ResolveLayout(base / "exe"));
  const bool listed = std::any_of(plan.remove.begin(), plan.remove.end(), [&](const UninstallPart& p) {
    return p.what == "Your DLSS file" && p.path == base / "exe" / "dlss";
  });
  const bool left = std::any_of(plan.others.begin(), plan.others.end(), [&](const fs::path& p) {
    return p.filename() == "dlss";
  });
  Check(listed && !left, "dlss: the uninstaller removes the DLSS folder");
  fs::remove_all(base, ec);
}

// The arcade folder (fm4setup/arcade.h): made-up zips that list the chips' names and CRC-32s
// over a byte of filler each (no ROM data), checked against the converter's own tables and its registry.
static void ArcadeTests(const fs::path& repo, const fs::path& scratch) {
  std::error_code ec;
  // The tables match the scripts': every (chip, CRC-32) model3car.py / model2car.py name, and no other.
  {
    std::set<std::pair<std::string, uint32_t>> script, ours;
    const std::regex pair_re(R"re("((?:mpr|epr)-[0-9a-z]+\.[0-9]+)"\s*[,:]\s*0x([0-9A-Fa-f]{8}))re");
    for (const char* f : {"model3car.py", "model2car.py"}) {
      std::ifstream in(repo / "scripts" / "data" / f, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      for (std::sregex_iterator it(text.begin(), text.end(), pair_re), end; it != end; ++it) {
        script.insert({(*it)[1].str(), uint32_t(std::stoul((*it)[2].str(), nullptr, 16))});
      }
    }
    for (const ArcadeSet& s : ArcadeSets()) {
      for (const ArcadeChip& c : s.chips) ours.insert({c.name, c.crc32});
    }
    Check(!script.empty() && script == ours, "arcade: the sets' chips and CRC-32s are model3car.py's and model2car.py's (" +
                                                 std::to_string(ours.size()) + " chips, the scripts " +
                                                 std::to_string(script.size()) + ")");
  }
  const fs::path root = scratch / "arcade";
  fs::remove_all(root, ec);
  Layout layout;
  layout.exe_dir = root / "FM4ever";
  layout.paths = DefaultInstallPaths(layout.exe_dir);
  layout.paths.user = root / "user";
  fs::create_directories(layout.exe_dir, ec);
  Check(ArcadeFolder(layout) == layout.exe_dir / "arcade", "arcade: the folder is <FM4ever's folder>\\arcade");
  // No arcade folder: nothing found, nothing said.
  ArcadeScan none = ScanArcadeFolder(ArcadeFolder(layout));
  Check(!none.folder && none.sets.empty() && none.log.empty(), "arcade: no folder, no sets, no log lines");
  std::vector<ArcadeCar> cars;
  std::string err;
  int set_rev = 0;
  const bool reg = LoadArcadeRegistry(repo / "scripts" / "data" / "arcade_cars.json", cars, &err, &set_rev);
  Check(reg && cars.size() == 6, "arcade: the registry's 6 cars (" + err + ")");
  Check(set_rev >= 1, "arcade: the registry's one revision for the set (" + std::to_string(set_rev) + ")");
  // every donor here (the donor checks below say otherwise)
  const ArcadeDonorCheck all_here = [](const std::string&) { return std::string(); };
  Check(PlanArcade(cars, none, layout, all_here).jobs.empty(), "arcade: no folder, no cars to convert");

  auto set_of = [](const char* key) {
    for (const ArcadeSet& s : ArcadeSets()) {
      if (key == std::string(s.key)) return &s;
    }
    return static_cast<const ArcadeSet*>(nullptr);
  };
  auto zip_of = [](const ArcadeSet& s, const char* wrong = nullptr) {
    std::vector<ZipIn> items;
    for (const ArcadeChip& c : s.chips) {
      // the first chip named in upper case (the names count without regard to case); `wrong` gets another CRC-32
      std::string name = c.name;
      if (&c == &s.chips.front()) {
        for (char& ch : name) ch = char(std::toupper(static_cast<unsigned char>(ch)));
      }
      items.push_back({name, {0x00}, 0, int64_t(wrong && std::string(wrong) == c.name ? c.crc32 ^ 1 : c.crc32)});
    }
    items.push_back({"readme.txt", {'h', 'i'}, 0});
    return items;
  };
  const fs::path dir = ArcadeFolder(layout);
  fs::create_directories(dir, ec);
  // Scud Race under another name, Daytona USA with one chip of another version, an unrelated zip, a text file.
  Check(WriteZip(dir / "My Scud Race.ZIP", zip_of(*set_of("scuda.zip")), false), "arcade: write the Scud Race test zip");
  Check(WriteZip(dir / "daytona.zip", zip_of(*set_of("daytona.zip"), "mpr-16525.18"), false),
        "arcade: write the Daytona USA test zip (one chip another version)");
  Check(WriteZip(dir / "other.zip", {{"something.bin", {1, 2, 3}, 0}}, false), "arcade: write an unrelated zip");
  std::ofstream(dir / "notes.txt") << "not a zip\n";
  fs::create_directories(dir / "sub", ec);
  Check(WriteZip(dir / "sub" / "daytona2.zip", zip_of(*set_of("daytona2.zip")), false),
        "arcade: write a Daytona USA 2 zip in a subfolder");
  ArcadeScan scan = ScanArcadeFolder(dir);
  std::string lines;
  for (const std::string& l : scan.log) lines += l + " | ";
  Check(scan.folder && scan.sets.size() == 1 && scan.sets.count("scuda.zip") &&
            scan.sets["scuda.zip"].filename() == "My Scud Race.ZIP",
        "arcade: Scud Race found by its chips under another name; nothing else (" + lines + ")");
  Check(lines.find("daytona.zip: 20 of Daytona USA's 20 chips, not the set FM4ever converts (mpr-16525.18 has CRC-32") !=
            std::string::npos,
        "arcade: the Daytona USA zip with a chip of another version is a log line");
  Check(lines.find("other.zip: no arcade set") != std::string::npos && lines.find("notes.txt") == std::string::npos &&
            lines.find("daytona2") == std::string::npos,
        "arcade: an unrelated zip logged, a text file and a subfolder's zip not looked at");
  // One set: Scud Race alone builds nothing, and the log lists what's missing
  {
    ArcadePlan p = PlanArcade(cars, scan, layout, all_here);
    std::string plog;
    for (const std::string& l : p.log) plog += l + " | ";
    Check(p.jobs.empty() && p.remove.empty() &&
              plog.find("arcade cars: not installed, needs Daytona USA, Daytona USA 2") != std::string::npos,
          "arcade: one zip of three: nothing to build, one log line (" + plog + ")");
  }
  // every set (made-up zips in another folder): the six cars
  const fs::path dir3 = root / "arcade3";
  fs::create_directories(dir3, ec);
  for (const char* k : {"scuda.zip", "daytona.zip", "daytona2.zip"}) {
    Check(WriteZip(dir3 / (std::string("set-") + k), zip_of(*set_of(k)), false), std::string("arcade: write a ") + k + " test zip");
  }
  const ArcadeScan all = ScanArcadeFolder(dir3);
  std::vector<ArcadeJob> jobs = PlanArcade(cars, all, layout, all_here).jobs;
  Check(jobs.size() == 6, "arcade: every set and donor: the six cars (" + std::to_string(jobs.size()) + ")");
  if (!jobs.empty()) {
    const std::vector<std::string> a = ArcadeBuildArgs(jobs[0], root / "out", ContentStore(layout) / "00000002");
    std::string joined;
    for (const std::string& s : a) joined += s + " ";
    Check(a.size() > 3 && a[0] == "build" && a[2] == "--rom" && joined.find("--voice-rom scuda.zip=") != std::string::npos &&
              joined.find("--voice-rom daytona.zip=") != std::string::npos &&
              joined.find("--voice-file") == std::string::npos && joined.find("--fm4-store") != std::string::npos,
          "arcade: build arguments: --rom, every set's --voice-rom, --fm4-store, never --voice-file");
  }
  const ArcadeCar* mcl = nullptr;
  const ArcadeCar* hornet = nullptr;
  for (const ArcadeCar& c : cars) {
    if (c.media == "MCL_F1GTRScud_96") mcl = &c;
    if (c.media == "CHE_HornetDaytona_94") hornet = &c;
  }
  if (mcl && hornet) {
    const fs::path store = ContentStore(layout);
    auto install = [&](const ArcadeCar& c, bool voice) {
      fs::create_directories(store / "00000002" / c.package / "FM4ever", ec);
      fs::create_directories(store / "Headers" / "00000002", ec);
      std::ofstream(store / "Headers" / "00000002" / (c.package + ".header")) << "h";
      if (voice) std::ofstream(store / "00000002" / c.package / "FM4ever" / "unlock.wav") << "w";
    };
    install(*mcl, true);
    install(*hornet, false);
    auto planned = [&](const ArcadeCar& c) {
      for (const ArcadeJob& j : PlanArcade(cars, all, layout, all_here).jobs) {
        if (j.car.media == c.media) return true;
      }
      return false;
    };
    Check(!planned(*mcl) && planned(*hornet),
          "arcade: an installed car with its voice is left alone, one without it (from before) replaced");
    // a donor missing (no Porsche Expansion Pack): nothing built, every installed one goes
    const ArcadeDonorCheck no_porsche = [](const std::string& m) {
      return m == "POR_911GT2_95" ? std::string("FM4's Porsche Expansion Pack") : std::string();
    };
    ArcadePlan p = PlanArcade(cars, all, layout, no_porsche);
    std::string plog;
    for (const std::string& l : p.log) plog += l + " | ";
    Check(p.jobs.empty() && p.remove.size() == 2 &&
              plog.find("arcade cars: not installed, needs FM4's Porsche Expansion Pack (for the 911 GT2)") !=
                  std::string::npos,
          "arcade: a donor missing: nothing built, every installed arcade car removed, the log names the pack (" + plog + ")");
    // a zip missing too: both named
    p = PlanArcade(cars, scan, layout, no_porsche);
    plog.clear();
    for (const std::string& l : p.log) plog += l + " | ";
    Check(p.jobs.empty() && p.remove.size() == 2 &&
              plog.find("needs Daytona USA, Daytona USA 2, FM4's Porsche Expansion Pack (for the 911 GT2)") != std::string::npos,
          "arcade: everything missing listed in one line (" + plog + ")");
    // no set at all: the installed ones still go (the set can't be complete), said in the log
    p = PlanArcade(cars, none, layout, all_here);
    Check(p.jobs.empty() && p.remove.size() == 2 && p.log.size() == 1, "arcade: no zips: the installed arcade cars go");
    // One revision for the set. Installed cars recorded at an older one (no record: 1) are counted, and
    // converted again only when the player pressed the update button; never on their own.
    {
      install(*hornet, true);  // both installed with their voices: only the revision decides now
      ArcadeRevision r;
      r.set_rev = 2;
      ArcadePlan q = PlanArcade(cars, all, layout, all_here, &r);
      Check(q.behind == 2 && q.jobs.size() == 4 && q.set_rev == 2,
            "arcade revision: the set at 2, two installed with no record (1): counted, not converted on their own (" +
                std::to_string(q.behind) + " behind, " + std::to_string(q.jobs.size()) + " jobs)");
      r.update = true;
      q = PlanArcade(cars, all, layout, all_here, &r);
      Check(q.behind == 2 && q.jobs.size() == 6, "arcade revision: the update pressed: the two converted again with the four new");
      r.recorded[mcl->package] = 2;
      r.recorded[hornet->package] = 2;
      q = PlanArcade(cars, all, layout, all_here, &r);
      Check(q.behind == 0 && q.jobs.size() == 4, "arcade revision: both recorded at the set's revision: current");
      r.recorded[hornet->package] = 1;
      r.update = false;
      q = PlanArcade(cars, all, layout, all_here, &r);
      Check(q.behind == 1, "arcade revision: one car of the set behind, one counted (the set's one revision)");
      q = PlanArcade(cars, scan, layout, all_here, &r);
      Check(q.behind == 0 && q.jobs.empty(), "arcade revision: a set that can't be made here: nothing counted or offered");
      ArcadeRevision current;
      q = PlanArcade(cars, all, layout, all_here, &current);
      Check(q.behind == 0 && q.jobs.size() == 4, "arcade revision: the set at 1 and no record: nothing behind");
    }
  }  // Where the donors are: disc 1, else the pack that carries them (the repo's index and extracted disc, if here)
  {
    const fs::path index = repo / "data" / "horizon" / "fm4packs.json";
    Layout l2 = layout;
    l2.paths.game = repo / "data" / "extracted" / "disc1";
    l2.paths.user = root / "user2";
    if (fs::exists(index, ec) && fs::exists(l2.paths.game / "media" / "cars" / "CHE_2_MonteCarloSS_11.zip", ec)) {
      const ArcadeDonorCheck d = ArcadeDonorsOf(index, l2);
      Check(d("CHE_2_MonteCarloSS_11").empty() && d("POR_911GT2_95") == "FM4's Porsche Expansion Pack" &&
                d("FER_F40Competizione_89") == "FM4's 1950-2000 Model Year Car Pack",
            "arcade: donors: a disc car is here, pack cars need their pack (" + d("POR_911GT2_95") + ")");
    }
  }
  Check(ArcadeUnlockVoiceSet("scud") == "scuda.zip" && ArcadeUnlockVoiceSet("daytona") == "daytona.zip",
        "arcade: the unlock voices' sets");
  fs::remove_all(root, ec);
}

// ---- The update core (fm4setup/release_update.h): made-up releases, signed with a key made here ----

namespace update_tests {

struct Key {
  uint8_t secret[64];
  Ed25519PublicKey pub;
};

static Key MakeKey(uint8_t fill) {
  Key k;
  uint8_t seed[32];
  std::memset(seed, fill, sizeof seed);
  crypto_ed25519_key_pair(k.secret, k.pub.data(), seed);
  return k;
}

static std::string Sign(const Key& k, const std::string& text) {
  uint8_t sig[64];
  crypto_ed25519_sign(sig, k.secret, reinterpret_cast<const uint8_t*>(text.data()), text.size());
  return ToHex(sig, sizeof sig) + "\n";
}

static std::string ShaOf(const std::string& text) {
  Sha256 s;
  s.Update(text.data(), text.size());
  const Sha256Digest d = s.Final();
  return ToHex(d.data(), d.size());
}

static std::vector<uint8_t> Bytes(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

static std::string JsonQ(const std::string& s) {
  std::string q = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') q.push_back('\\');
    q.push_back(c);
  }
  return q + "\"";
}

struct SpecFile {
  std::string path, data;
  std::string replace = "changed";
  int64_t claimed_size = -1;  // >= 0: what the list says instead of the real size
  bool exec = false;          // the list's exec (Linux's programs)
};

struct Spec {
  std::string version = "0.5.0";
  std::string min_setup = "0.4.0";
  std::string game_code = "kit";
  std::string built_by = "\"fm4_game.dll\"";
  std::vector<SpecFile> files;
  std::vector<std::string> retired;
  std::map<std::string, std::string> zip_instead;  // what the zip holds for a path, whatever the list says
  std::set<std::string> zip_lacks;
  std::vector<ZipIn> zip_extra;
  std::function<void(std::string&)> edit_inner, edit_outer;
  bool inner_list = true;
};

static std::string ListText(const Spec& s, const std::string& zip_sha, uint64_t zip_size) {
  std::string t = "{\n  \"version\": " + JsonQ(s.version) + ",\n  \"flavour\": \"development\",\n  \"notes\": [\"A note.\"],\n";
  t += "  \"zip_sha256\": " + JsonQ(zip_sha) + ",\n  \"zip_size\": " + std::to_string(zip_size) + ",\n";
  t += "  \"min_setup_version\": " + JsonQ(s.min_setup) + ",\n  \"game_code\": " + JsonQ(s.game_code) + ",\n  \"retired\": [";
  for (size_t i = 0; i < s.retired.size(); ++i) t += (i ? "," : "") + JsonQ(s.retired[i]);
  t += "],\n  \"built_by_setup\": [" + s.built_by + "],\n  \"files\": [\n";
  for (size_t i = 0; i < s.files.size(); ++i) {
    const SpecFile& f = s.files[i];
    const uint64_t size = f.claimed_size >= 0 ? uint64_t(f.claimed_size) : f.data.size();
    t += std::string(i ? ",\n" : "") + "    {\"path\":" + JsonQ(f.path) + ",\"size\":" + std::to_string(size) + ",\"sha256\":\"" + ShaOf(f.data) +
         "\",\"exec\":" + (f.exec ? "true" : "false") + ",\"replace\":\"" + f.replace + "\"}";
  }
  return t + "\n  ]\n}\n";
}

struct Made {
  fs::path zip;
  std::string outer, outer_sig;
};

static Made MakeRelease(const fs::path& zip, const Spec& s, const Key& k) {
  std::string inner = ListText(s, "", 0);
  if (s.edit_inner) s.edit_inner(inner);
  std::vector<ZipIn> items;
  for (const SpecFile& f : s.files) {
    if (s.zip_lacks.count(f.path)) continue;
    const auto it = s.zip_instead.find(f.path);
    items.push_back({"FM4ever/" + f.path, Bytes(it == s.zip_instead.end() ? f.data : it->second), 8});
  }
  if (s.inner_list) {
    items.push_back({"FM4ever/release.json", Bytes(inner), 8});
    items.push_back({"FM4ever/release.json.sig", Bytes(Sign(k, inner)), 8});
  }
  items.insert(items.end(), s.zip_extra.begin(), s.zip_extra.end());
  std::error_code ec;
  fs::create_directories(zip.parent_path(), ec);
  WriteZip(zip, items, false);
  Made m;
  m.zip = zip;
  m.outer = ListText(s, Sha256File(zip), fs::file_size(zip, ec));
  if (s.edit_outer) s.edit_outer(m.outer);
  m.outer_sig = Sign(k, m.outer);
  return m;
}

static void PutFile(const fs::path& p, const std::string& text) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream(p, std::ios::binary) << text;
}

static std::string GetFile(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// The player's files in a made-up install: a save, settings, the game, ROMs, a DLSS file, the kept build folder.
static const std::vector<std::pair<std::string, std::string>>& PlayerFiles() {
  static const std::vector<std::pair<std::string, std::string>> k = {
      {"fm4.user.toml", "user_xuid = \"E000123456789ABC\"\nuser_gamertag = \"Tester\"\n"},
      {"fm4.user.toml.bak", "user_gamertag = \"Older\"\n"},
      {"portable.txt", "portable"},
      {"fm4-run.log", "a log"},
      {"nvngx_dlss.dll", "an older install's DLSS file"},
      {"game/default.xex", "the game"},
      {"update/default.xexp", "the title update"},
      {"user/E000123456789ABC/4D530910/00000001/ForzaProfile/a", "the player's career"},
      {"user/fm4_setup.txt", "text_size=large\n"},
      {"user/fm4_installed/pack", "installed"},
      {"cache/shaders/x", "shaders"},
      {"logs/fm4_001.log", "log"},
      {"backups/auto-20261016/a", "a save backup"},
      {"dlss/nvngx_dlss.dll", "the player's DLSS file"},
      {"screenshots/FM4 1.png", "a screenshot"},
      {"benchmarks/history.csv", "results"},
      {"arcade/scud.zip", "the player's ROMs"},
      {"gamebuild/work/fm4/object.o", "the kept build"},
      {"my", "not FM4ever's"},
  };
  return k;
}

static const char* const kDlls[3] = {"fm4_game.dll", "fm4_XMediaFacade_default.dll", "fm4_SpeechFacade_default.dll"};

// The game code's three files as this system names them (kDlls on Windows; the .so files on Linux, which the game-code
// and stamp tests need there: the run of these tests on the Deck, found them made with .dll names).
static const std::vector<std::string>& HostDlls() {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> v;
    for (const GameModule& m : kGameModules) v.push_back(GameModuleFile(m, kHostGameBuildTarget));
    return v;
  }();
  return names;
}

static std::string ExpectedJson() {
  std::string set;
  for (const std::string& d : HostDlls()) set += std::string(set.empty() ? "" : ",") + JsonQ(d) + ":" + JsonQ(ShaOf("built " + d));
  return "{\"x86-64-v2\":{" + set + "},\"x86-64-v3\":{" + set + "}}\n";
}

// Version 0.4.0's program files; the new release's; and an install of the old, with the player's files in it.
static std::vector<SpecFile> OldFiles() {
  return {{"FM4ever.exe", "old game"},        {"FM4ever-Setup.exe", "old setup"},      {"rexruntime.dll", "old runtime"},
          {"fm4.toml", "old settings", "always"}, {"inventory.json", "same inventory"}, {"LICENSE.md", "same licence"},
          {"python/same.py", "same"},         {"python/lib/keep.py", "same too"},      {"python/old_mod.py", "a retired file"},
          {"oldpkg/deep/gone.dll", "no longer shipped"}, {"gamebuild/expected.json", ExpectedJson()}};
}

static Spec NewSpec() {
  Spec s;
  s.files = {{"FM4ever.exe", "NEW game"},          {"FM4ever-Setup.exe", "NEW setup"},   {"rexruntime.dll", "NEW runtime"},
             {"fm4.toml", "NEW settings", "always"}, {"inventory.json", "same inventory"}, {"LICENSE.md", "same licence"},
             {"python/same.py", "same"},           {"python/lib/keep.py", "same too"},   {"python/new/added.py", "an added file"},
             {"art/empty.bin", ""},                {"gamebuild/expected.json", ExpectedJson()}};
  s.retired = {"python/old_mod.py", "was/never/here.txt"};
  return s;
}

static void MakeOldInstall(const fs::path& dir, const Key& k, const std::vector<SpecFile>& extra = {}) {
  Spec old;
  old.version = "0.4.0";
  old.files = OldFiles();
  old.files.insert(old.files.end(), extra.begin(), extra.end());
  for (const SpecFile& f : old.files) PutFile(dir / PathFromUtf8(f.path), f.data);
  const std::string list = ListText(old, "", 0);
  PutFile(dir / "release.json", list);
  PutFile(dir / "release.json.sig", Sign(k, list));
  for (const auto& [path, text] : PlayerFiles()) PutFile(dir / PathFromUtf8(path), text);
  for (const char* d : kDlls) PutFile(dir / d, std::string("built ") + d);
  PutFile(dir / "gamecode.stamp", "fm4ever_version=0.4.0\n");
}

static void MakeNewInstall(const fs::path& dir, const fs::path& old_dir, const Spec& s, const Key& k) {
  std::error_code ec;
  fs::copy(old_dir, dir, fs::copy_options::recursive, ec);
  fs::remove_all(dir / "oldpkg", ec);
  fs::remove(dir / "python" / "old_mod.py", ec);
  for (const SpecFile& f : s.files) PutFile(dir / PathFromUtf8(f.path), f.data);
  for (const std::string& r : s.retired) fs::remove(dir / PathFromUtf8(r), ec);
  const std::string inner = ListText(s, "", 0);
  PutFile(dir / "release.json", inner);
  PutFile(dir / "release.json.sig", Sign(k, inner));
  // The old install is flat, as 0.4.12 and older were: the new setup moves its game code into bin\, stamped there.
  fs::create_directories(dir / "bin", ec);
  for (const char* d : kDlls) fs::rename(dir / d, dir / "bin" / d, ec);
  fs::remove(dir / "gamecode.stamp", ec);
  std::string why;
  // As setup writes it: for the game in the folder (a "NEW game" from earlier: release.json's version, form 1).
  const InstalledGame game = ReadInstalledGame(dir);
  WriteGameCodeStamp(dir, game.version.empty() ? s.version : game.version, &why, game.stamp_form);
}

struct PowerCut {};

static GameBuildKit KitOf(const fs::path& dir) {
  GameBuildKit kit;
  kit.expected = dir / "gamebuild" / "expected.json";
  return kit;
}

static ReleaseCheckInput InputOf(const Made& m, const Key& k) {
  ReleaseCheckInput in;
  in.zip = m.zip;
  in.key = k.pub;
  in.installed_version = "0.4.0";
  in.setup_version = "0.4.0";
  return in;
}

// The whole update, start to end, as far as it goes. "" when it went through; else where it stopped.
static std::string RunAll(const fs::path& dir, const ReleaseCheckInput& in, const UpdateControl& c) {
  UpdateLock lock;
  std::string why;
  if (!lock.Acquire(dir, 0, &why)) return "lock: " + why;
  CheckedRelease rel;
  if (!CheckReleaseZip(in, rel, &why)) return "check: " + why;
  UpdatePlan plan;
  if (!PlanUpdate(dir, rel, plan, c, &why)) return "plan: " + why;
  if (!StageUpdate(lock, dir, rel, in.installed_version, plan, c, &why)) return "stage: " + why;
  const UpdateResult sw = SwapUpdate(lock, dir, c);
  if (sw.outcome != UpdateOutcome::kNeedsFinish) return "swap: " + sw.error;
  const UpdateResult fin = FinishUpdate(lock, dir, c);
  if (fin.outcome != UpdateOutcome::kNeedsGameCode) return "finish: " + fin.error;
  if (!CompleteUpdate(lock, dir, KitOf(dir), c, &why)) return "complete: " + why;
  return {};
}

// What the next start of setup does: recovery, then whatever is left of the update.
static std::string Settle(const fs::path& dir, const UpdateControl& c) {
  UpdateLock lock;
  std::string why;
  if (!lock.Acquire(dir, 0, &why)) return "lock: " + why;
  UpdateResult r = RecoverUpdate(lock, dir, c);
  if (r.outcome == UpdateOutcome::kNeedsFinish) r = FinishUpdate(lock, dir, c);
  if (r.outcome == UpdateOutcome::kCouldNotGoBack || r.outcome == UpdateOutcome::kDamaged) return "stuck: " + r.error;
  if (r.outcome == UpdateOutcome::kNeedsGameCode && !CompleteUpdate(lock, dir, KitOf(dir), c, &why)) return "complete: " + why;
  return {};
}

// The install is, file by file, the complete old version or the complete new one, with no working files or
// emptied folders about. Which: 'o', 'n', or 0 with *why saying what is wrong.
static char WhichVersion(const fs::path& dir, const fs::path& old_tree, const fs::path& new_tree, std::string* why) {
  std::error_code ec;
  if (fs::exists(dir / ".fm4update", ec)) {
    *why = ".fm4update is still there";
    return 0;
  }
  std::string w1, w2;
  if (SameTree(dir, old_tree, &w1)) {
    if (fs::exists(dir / "python" / "new", ec) || fs::exists(dir / "art", ec)) {
      *why = "a folder the update made is still there";
      return 0;
    }
    return 'o';
  }
  if (SameTree(dir, new_tree, &w2)) {
    if (fs::exists(dir / "oldpkg", ec)) {
      *why = "a folder the update emptied is still there";
      return 0;
    }
    return 'n';
  }
  *why = "old: " + w1 + "; new: " + w2;
  return 0;
}

static void FreshCopy(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::remove_all(to, ec);
  fs::copy(from, to, fs::copy_options::recursive, ec);
}

static void NameTests(const fs::path& repo) {
  for (const char* bad : {"", "../x", "a/../b", "..", ".", "/abs", "C:/x", "C:x", "a\\b", "a/./b", "a//b", "a/", "con", "CON.txt", "aux.py",
                          "a/nul.tar.gz", "COM1", "lpt9.x", "conin$", "foo.", "foo ", "a./b", "a /b", "FM4EVE~1.TOM", "dir~2/x", "x\xC3\xA9.txt",
                          "x\ty", "a:b", "file.txt:stream", "a?b", "a*b", "a<b", "a>b", "a|b", "a\"b"}) {
    Check(!ZipNameProblem(bad).empty(), std::string("zip name refused: '") + bad + "'");
  }
  Check(!ZipNameProblem(std::string(1025, 'a')).empty() && !ZipNameProblem(std::string(256, 'a')).empty(), "zip name refused: too long");
  for (const char* good : {"python/numpy/core.py", "a.b.c", "console.txt", "com0.txt", "com10.txt", "lpt", "Con-figure.txt", ".hidden/x", "a~b.txt",
                           "gamebuild/lib/clang/22/include/x.h", "FM4ever-Setup.exe"}) {
    Check(ZipNameProblem(good).empty(), std::string("zip name allowed: '") + good + "': " + ZipNameProblem(good));
  }
  ZipEntry e;
  e.name = "ok.txt";
  Check(ZipEntryProblem(e).empty(), "zip entry: an ordinary one is fine");
  ZipEntry b = e;
  b.backslash = true;
  Check(!ZipEntryProblem(b).empty(), "zip entry refused: a backslash in the stored name");
  ZipEntry link = e;
  link.made_on = 3;
  link.external_attrs = 0xA1FF0000u;
  Check(!ZipEntryProblem(link).empty(), "zip entry refused: a symbolic link");
  ZipEntry rep = e;
  rep.external_attrs = 0x400;
  Check(!ZipEntryProblem(rep).empty(), "zip entry refused: a reparse point");
  ZipEntry pw = e;
  pw.flags = 1;
  Check(!ZipEntryProblem(pw).empty(), "zip entry refused: a password");
  ZipEntry m = e;
  m.method = 14;
  Check(!ZipEntryProblem(m).empty(), "zip entry refused: a method setup can't read");
  ZipEntry d = e;
  d.name = "folder/";
  Check(!ZipEntryProblem(d).empty(), "zip entry refused: a folder entry");

  // The protected names: each refused, with any case; the tables are the release checker's.
  for (const char* p : {"fm4.user.toml", "FM4.USER.TOML", "fm4.user.toml.bak", "fm4.toml.old", "game/default.xex", "update/x", "user/save", "cache/x",
                        "logs/x", "backups/x", "dlss/nvngx_dlss.dll", "screenshots/x.png", "benchmarks/h.csv", "arcade/scud.zip", "gamebuild/work/x.o",
                        "Gamebuild/WORK/x.o", "portable.txt", "fm4-run.log", "imgui.ini", "nvngx_dlss.dll", "python/nvngx_dlss.dll", "sl.dlss_g.dll",
                        "fm4_game.dll", "FM4_GAME.DLL", "fm4_XMediaFacade_default.dll", "fm4_SpeechFacade_default.dll", "gamecode.stamp", "x.new",
                        "FM4ever.exe.fm4old", "a/b.fm4key", "fpk.exe", "art/prompts/loading.png", ".fm4update/journal.json", "fm4_installed/x", "fm4_convert/x",
                        "fm4ever_update_tool.exe", "fm4ever_release_sign.exe", "bin/fm4_game.dll", "BIN/FM4_GAME.DLL", "bin/fm4_XMediaFacade_default.dll",
                        "bin/fm4_SpeechFacade_default.dll", "bin/gamecode.stamp", "bin/nvngx_dlss.dll"}) {
    Check(!ReleasePathProblem(p).empty(), std::string("protected: ") + p);
  }
  for (const char* p : {"FM4ever.exe", "fm4.toml", "gamebuild/expected.json", "gamebuild/working/x", "python/update/x.py", "convert/game/x", "art/user/x.png",
                        "games/x", "LICENSE.md", "bin/rexgpu-xenos.dll", "bin/inventory.json", "bin/sl.interposer.dll", "bin/pipeline-keys.fm4pkey",
                        "rexgpu-xenos.dll", "inventory.json"}) {
    Check(ReleasePathProblem(p).empty(), std::string("not protected: ") + p + ": " + ReleasePathProblem(p));
  }
  const std::string ps1 = GetFile(repo / "scripts" / "build" / "ReleaseFiles.ps1");
  size_t names = 0;
  for (const char* table : {"$ReleaseProtectedFiles = ", "$ReleaseProtectedFolders = ", "$ReleaseProtectedPatterns = ", "$ReleaseBuiltBySetup = "}) {
    const size_t at = ps1.find(table);
    Check(at != std::string::npos, std::string("the release checker has its table ") + table);
    if (at == std::string::npos) continue;
    // To the end of the statement: a line that doesn't end in a comma.
    size_t end = at;
    for (;;) {
      end = ps1.find('\n', end);
      if (end == std::string::npos || ps1[end - 1] != ',') break;
      ++end;
    }
    const std::string body = ps1.substr(at, end - at);
    const std::regex quoted(R"re('([^']+)')re");
    for (std::sregex_iterator it(body.begin(), body.end(), quoted), last; it != last; ++it) {
      std::string n = (*it)[1].str();
      if (n[0] == '*') n = "x" + n.substr(1);
      else if (std::string(table).find("Folders") != std::string::npos) n += "/x";
      ++names;
      Check(!ReleasePathProblem(n).empty(), "the release checker's protected name is the core's too: " + n);
    }
  }
  Check(names >= 30, "the release checker's tables were read: " + std::to_string(names) + " names");
}

static void ListTests() {
  const Key k = MakeKey(1);
  Spec s = NewSpec();
  std::string text = ListText(s, "", 0), why;
  ReleaseList list;
  Check(ParseReleaseList(text, list, &why) && list.version == "0.5.0" && list.files.size() == s.files.size() && list.files[3].replace == "always",
        "list: a good one is read: " + why);
  auto refused = [&](const std::string& what, const std::function<void(Spec&)>& edit) {
    Spec t = NewSpec();
    edit(t);
    ReleaseList l;
    std::string w;
    const bool ok = ParseReleaseList(ListText(t, "", 0), l, &w);
    Check(!ok, "list refused: " + what + " (" + w + ")");
  };
  refused("a protected file", [](Spec& t) { t.files.push_back({"fm4.user.toml", "x"}); });
  refused("a protected folder", [](Spec& t) { t.files.push_back({"gamebuild/work/x.o", "x"}); });
  refused("a zip-slip name", [](Spec& t) { t.files.push_back({"../../evil.dll", "x"}); });
  refused("names that differ only by case", [](Spec& t) {
    t.files.push_back({"Python/Same.py", "x"});
  });
  refused("naming itself", [](Spec& t) { t.files.push_back({"release.json", "x"}); });
  refused("a retired protected name", [](Spec& t) { t.retired.push_back("user/E000123456789ABC/save"); });
  refused("a retired game-code DLL", [](Spec& t) { t.retired.push_back("fm4_game.dll"); });
  refused("a retired zip-slip name", [](Spec& t) { t.retired.push_back("../outside.txt"); });
  refused("an unknown game-code file", [](Spec& t) { t.built_by = "\"other.dll\""; });
  refused("an entry over 1 GB", [](Spec& t) { t.files[0].claimed_size = int64_t(kMaxReleaseFileBytes) + 1; });
  refused("over 3 GB in all", [](Spec& t) {
    for (int i = 0; i < 4; ++i) t.files[size_t(i)].claimed_size = int64_t(kMaxReleaseFileBytes);
  });
  refused("a bad game_code", [](Spec& t) { t.game_code = "maybe"; });
  refused("a bad version", [](Spec& t) { t.version = "soon"; });
  refused("a bad min_setup_version", [](Spec& t) { t.min_setup = "1.x"; });
  Check(!ParseReleaseList("not json", list, &why), "list refused: not JSON");
  Check(!ParseReleaseList("{}", list, &why), "list refused: empty");
  Check(!ParseReleaseList(std::string(size_t(kMaxReleaseListBytes) + 1, ' '), list, &why), "list refused: over 16 MB");

  const std::string sig = Sign(k, text);
  Check(VerifyReleaseList(text, sig, k.pub, list, &why), "list: verified with its key");
  Check(!VerifyReleaseList(text + " ", sig, k.pub, list, &why), "list refused: a changed list");
  Check(!VerifyReleaseList(text, sig, MakeKey(2).pub, list, &why), "list refused: the wrong key");
  Check(!VerifyReleaseList(text, "", k.pub, list, &why) && !VerifyReleaseList(text, "zz", k.pub, list, &why), "list refused: no signature");

  // The built-in key is the player's, and only setup/CMakeLists.txt sets it.
  Check(ToHex(BuiltInReleaseKey().data(), BuiltInReleaseKey().size()) == "3cac349b3e88cb0df2df3be178cd23724bd1df9cd7c5d2604832f632c79daba4",
        "the built-in key is the release key");
  ReleaseCheckInput fresh;
  Check(fresh.key == BuiltInReleaseKey(), "a check uses the built-in key unless told otherwise");
  Check(!VerifyReleaseList(text, sig, BuiltInReleaseKey(), list, &why), "a test key's list is refused under the built-in key");
}

static void CheckTests(const fs::path& base) {
  const Key k = MakeKey(1);
  const fs::path zips = base / "zips";
  Made good = MakeRelease(zips / "good.zip", NewSpec(), k);
  CheckedRelease rel;
  std::string why;
  ReleaseCheckInput in = InputOf(good, k);
  Check(CheckReleaseZip(in, rel, &why), "release: a zip by itself passes on its inner list: " + why);
  Check(rel.list.zip_sha256.empty() && rel.list.zip_size == 0 && rel.entries.size() == NewSpec().files.size(),
        "release: the inner list has empty zip fields, and the two list files aren't among the entries");
  ReleaseCheckInput both = in;
  both.outer_list = good.outer;
  both.outer_signature = good.outer_sig;
  Check(CheckReleaseZip(both, rel, &why), "release: a zip with its outer list passes: " + why);

  auto refused = [&](const std::string& what, const ReleaseCheckInput& i) {
    CheckedRelease r;
    std::string w;
    Check(!CheckReleaseZip(i, r, &w), "release refused: " + what + " (" + w + ")");
  };
  auto refused_spec = [&](const std::string& what, const std::function<void(Spec&)>& edit, bool outer) {
    Spec s = NewSpec();
    edit(s);
    Made m = MakeRelease(zips / "case.zip", s, k);
    ReleaseCheckInput i = InputOf(m, k);
    if (outer) {
      i.outer_list = m.outer;
      i.outer_signature = m.outer_sig;
    }
    refused(what, i);
  };
  // Signatures and keys.
  {
    ReleaseCheckInput i = both;
    i.outer_signature[0] = i.outer_signature[0] == '0' ? '1' : '0';
    refused("a bad outer signature", i);
    i = both;
    i.outer_signature.clear();
    refused("an outer list with no signature", i);
    i = in;
    i.key = MakeKey(2).pub;
    refused("the wrong key, inner list", i);
    i = both;
    i.key = MakeKey(2).pub;
    refused("the wrong key, outer list", i);
    i = in;
    i.key = BuiltInReleaseKey();
    refused("a test key's release under the built-in key", i);
    i = both;
    i.outer_list.insert(i.outer_list.size() - 2, " ");
    refused("a tampered outer list", i);
  }
  refused_spec("a tampered inner list (signed before the change)", [&](Spec& s) {
    s.edit_inner = nullptr;
    s.zip_extra.clear();
    s.zip_instead.clear();
    s.inner_list = false;
    const std::string t = ListText(s, "", 0);
    s.zip_extra.push_back({"FM4ever/release.json", Bytes(t + " "), 8});
    s.zip_extra.push_back({"FM4ever/release.json.sig", Bytes(Sign(k, t)), 8});
  }, false);
  refused_spec("no signed list in the zip", [](Spec& s) { s.inner_list = false; }, false);
  // The two lists against each other, each properly signed.
  refused_spec("an inner list that differs from the outer", [](Spec& s) {
    s.edit_outer = [](std::string& t) {
      const size_t at = t.find("A note.");
      t.replace(at, 7, "B note.");
    };
  }, true);
  refused_spec("an inner list with zip fields", [](Spec& s) {
    s.edit_inner = [](std::string& t) {
      const size_t at = t.find("\"zip_size\": 0");
      t.replace(at, 13, "\"zip_size\": 7");
    };
  }, false);
  // The zip against its list.
  {
    ReleaseCheckInput i = both;
    Made other = MakeRelease(zips / "other.zip", NewSpec(), k);
    std::ofstream(other.zip, std::ios::binary | std::ios::app) << "x";
    i.zip = other.zip;
    refused("a zip that isn't the outer list's (size)", i);
  }
  refused_spec("an entry the list doesn't name", [](Spec& s) { s.zip_extra.push_back({"FM4ever/extra.dll", Bytes("x"), 8}); }, false);
  refused_spec("a listed file missing from the zip", [](Spec& s) { s.zip_lacks.insert("FM4ever.exe"); }, false);
  refused_spec("a listed file of another size in the zip", [](Spec& s) { s.zip_instead["FM4ever.exe"] = "a longer file than the list says"; }, false);
  refused_spec("an entry outside the FM4ever folder", [](Spec& s) { s.zip_extra.push_back({"elsewhere.txt", Bytes("x"), 8}); }, false);
  refused_spec("a folder entry", [](Spec& s) { s.zip_extra.push_back({"FM4ever/python/", {}, 0}); }, false);
  refused_spec("a case-only collision in the zip", [](Spec& s) { s.zip_extra.push_back({"FM4ever/fm4ever.EXE", Bytes("NEW game"), 8}); }, false);
  refused_spec("a second release.json in another case", [](Spec& s) { s.zip_extra.push_back({"FM4ever/RELEASE.JSON", Bytes("{}"), 8}); }, false);
  refused_spec("a method setup can't read", [](Spec& s) { s.zip_extra.push_back({"FM4ever/x.bin", Bytes("x"), 14}); }, false);
  {
    ZipIn link{"FM4ever/link", Bytes("../../outside"), 0};
    link.made_on = 3;
    link.attrs = 0xA1FF0000u;
    refused_spec("a symbolic link entry", [&](Spec& s) { s.zip_extra.push_back(link); }, false);
  }
  // Zip-slip names in the zip itself: each refused however it is listed, and nothing is written anywhere.
  for (const char* name : {"FM4ever/../../evil.txt", "FM4ever/a/../../../evil.txt", "../evil.txt", "/evil.txt", "C:/evil.txt", "C:evil.txt",
                           "FM4ever/C:/evil.txt", "FM4ever/a\\..\\..\\evil.txt", "..\\evil.txt", "FM4ever/con.txt", "FM4ever/AUX", "FM4ever/evil.txt.",
                           "FM4ever/evil.txt ", "FM4ever/FM4EVE~1.TOM", "FM4ever/fm4.user.toml:x", "FM4ever/x\xC3\xA9.txt"}) {
    const std::string n = name;
    refused_spec("the entry name '" + n + "'", [&](Spec& s) { s.zip_extra.push_back({n, Bytes("x"), 8}); }, false);
  }
  Check(!fs::exists(base / "evil.txt") && !fs::exists(zips.parent_path().parent_path() / "evil.txt"), "zip-slip: nothing was written");
  // A central directory that lies about the size: the list can't agree, and the data can't pass.
  {
    Made m = MakeRelease(zips / "lying.zip", NewSpec(), k);
    std::vector<uint8_t> z = ReadAll(m.zip);
    const std::string name = "FM4ever/FM4ever.exe";
    for (size_t i = 0; i + 46 < z.size(); ++i) {
      if (z[i] == 'P' && z[i + 1] == 'K' && z[i + 2] == 1 && z[i + 3] == 2 && !std::memcmp(&z[i + 46], name.data(), name.size())) {
        z[i + 24] = 0xFF;
        z[i + 25] = 0xFF;
        z[i + 26] = 0xFF;
        z[i + 27] = 0x7F;  // about 2 GB
        break;
      }
    }
    std::ofstream(m.zip, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(z.data()), std::streamsize(z.size()));
    ReleaseCheckInput i = InputOf(m, k);
    CheckedRelease r;
    std::string w;
    Check(!CheckReleaseZip(i, r, &w), "release refused: an entry over the limit by its central directory (" + w + ")");
  }
  // Versions.
  {
    ReleaseCheckInput i = in;
    i.installed_version = "0.6.0";
    CheckedRelease r;
    std::string w;
    Check(!CheckReleaseZip(i, r, &w) && r.not_newer, "release refused: a downgrade (" + w + ")");
    i.installed_version = "0.5.0";
    Check(!CheckReleaseZip(i, r, &w) && r.not_newer, "release refused: the same version (" + w + ")");
    i.allow_not_newer = true;
    i.installed_version = "0.6.0";
    Check(CheckReleaseZip(i, r, &w) && r.not_newer, "release: an older one only when the player said yes");
    i = in;
    i.installed_version = "not a version";
    refused("an installed version it can't read", i);
    i = in;
    i.setup_version = "0.3.9";
    Check(!CheckReleaseZip(i, r, &w) && r.setup_too_old, "release refused: this setup is older than min_setup_version (" + w + ")");
  }
}

static void FlowTests(const fs::path& base) {
  const Key k = MakeKey(1);
  std::error_code ec;
  const fs::path old_tree = base / "old-tree", new_tree = base / "new-tree", dir = base / "FM4ever";
  MakeOldInstall(old_tree, k);
  const Spec spec = NewSpec();
  MakeNewInstall(new_tree, old_tree, spec, k);
  const Made made = MakeRelease(base / "zips" / "flow.zip", spec, k);
  ReleaseCheckInput in = InputOf(made, k);
  in.outer_list = made.outer;
  in.outer_signature = made.outer_sig;
  UpdateControl quick;
  quick.rename_tries = 1;
  quick.delete_tries = 1;
  std::string why;

  // The whole way, old to new.
  FreshCopy(old_tree, dir);
  {
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "update: the lock");
    CheckedRelease rel;
    Check(CheckReleaseZip(in, rel, &why), "update: the check: " + why);
    UpdatePlan plan;
    Check(PlanUpdate(dir, rel, plan, quick, &why), "update: the plan: " + why);
    std::set<std::string> touched;
    for (const UpdateAction& a : plan.actions) touched.insert(a.path);
    Check(plan.actions.front().path == "gamecode.stamp" && plan.actions.back().path == "FM4ever-Setup.exe",
          "update plan: the stamp first, setup's own exe last");
    Check(touched.count("python/same.py") == 0 && touched.count("LICENSE.md") == 0 && plan.unchanged == 5,
          "update plan: unchanged files are left alone (" + std::to_string(plan.unchanged) + ")");
    Check(touched.count("oldpkg/deep/gone.dll") == 1 && touched.count("python/old_mod.py") == 1 && touched.count("was/never/here.txt") == 0,
          "update plan: what the old list had and this lacks goes, and retired names that exist");
    Check(touched.count("my") == 0 && touched.count("fm4_game.dll") == 0, "update plan: the player's files and the game code aren't in it");
    Check(!plan.settings_kept, "update plan: fm4.toml wasn't edited");
    Check(UpdateSpaceNeeded(plan, rel.list, 100) == 100 + plan.stage_bytes + kGameBuildBytes, "update plan: the space needed, with a game-code build");
    CheckedRelease none = rel;
    none.list.game_code = "none";
    Check(UpdateSpaceNeeded(plan, none.list, 100) == 100 + plan.stage_bytes, "update plan: the space needed, game code unchanged");
    Check(StageUpdate(lock, dir, rel, "0.4.0", plan, quick, &why), "update: staged: " + why);
    Check(SameTree(dir / ".fm4update" / "staging" / "python" / "new", dir / ".fm4update" / "staging" / "python" / "new", &why) &&
              GetFile(dir / "FM4ever.exe") == "old game" && GetFile(dir / "gamecode.stamp") == "fm4ever_version=0.4.0\n",
          "update: staging changes nothing in the install");
    UpdateJournal j;
    bool exists = false;
    Check(ReadUpdateJournal(dir, j, &exists, &why) && j.state == UpdateState::kStaged && j.from == "0.4.0" && j.to == "0.5.0", "update: the journal says staged");
    const UpdateResult sw = SwapUpdate(lock, dir, quick);
    Check(sw.outcome == UpdateOutcome::kNeedsFinish, "update: swapped: " + sw.error);
    Check(GetFile(dir / "FM4ever-Setup.exe") == "NEW setup" && GetFile(dir / "FM4ever-Setup.exe.fm4old") == "old setup",
          "update: setup's own exe is swapped, the old one kept as .fm4old");
    Check(!fs::exists(dir / "gamecode.stamp", ec), "update: the stamp is off during the update");
    const UpdateResult fin = FinishUpdate(lock, dir, quick);
    Check(fin.outcome == UpdateOutcome::kNeedsGameCode && fin.blocked.empty(), "update: finished: " + fin.error);
    Check(!fs::exists(dir / "FM4ever-Setup.exe.fm4old", ec), "update: the old files are deleted");
    // A flat install's game code, beside the exe until now: in bin\ once finished, none left at the top.
    bool moved = true;
    for (const char* d : kDlls) moved = moved && !fs::exists(dir / d, ec) && GetFile(dir / "bin" / d) == std::string("built ") + d;
    Check(moved && !fs::exists(dir / "gamecode.stamp", ec), "update: the flat install's game code is moved into bin\\, nothing of it left at the top");
    Check(GameCodeReady(KitOf(dir), dir), "update: the moved game code is the tested build (no rebuild needed)");
    // The game code: refused while a DLL isn't right, stamped once it is.
    PutFile(dir / "bin" / "fm4_game.dll", "built by some other kit");
    Check(!CompleteUpdate(lock, dir, KitOf(dir), quick, &why) && !fs::exists(dir / "bin" / "gamecode.stamp", ec), "update: no stamp while a game-code DLL is wrong (" + why + ")");
    Check(ReadUpdateJournal(dir, j, &exists, &why) && j.state == UpdateState::kFinishing, "update: the journal still says finishing");
    PutFile(dir / "bin" / "fm4_game.dll", "built fm4_game.dll");
    Check(CompleteUpdate(lock, dir, KitOf(dir), quick, &why), "update: complete: " + why);
    Check(GameCodeStampMatches(dir, "0.5.0", 1) && !GameCodeStampMatches(dir, "0.4.0", 1), "update: the stamp names the version and the DLLs (release.json's version, form 1)");
    Check(fs::exists(dir / "bin" / "gamecode.stamp", ec) && !fs::exists(dir / "gamecode.stamp", ec), "update: the stamp is in bin\\, beside the game code");
  }
  std::string w;
  Check(WhichVersion(dir, old_tree, new_tree, &w) == 'n', "update: the install is, file by file, the new version with the player's files untouched (" + w + ")");
  for (const auto& [path, text] : PlayerFiles()) {
    Check(GetFile(dir / PathFromUtf8(path)) == text, "update: untouched: " + path);
  }
  for (const char* d : kDlls) Check(GetFile(dir / "bin" / d) == std::string("built ") + d, std::string("update: untouched, in bin\\: ") + d);
  {
    PutFile(dir / "bin" / "fm4_game.dll", "built fm4_game.dll, and longer now");
    Check(!GameCodeStampMatches(dir, "0.5.0", 1), "stamp: a DLL of another size doesn't match");
  }

  // An old file that won't delete (the old setup slow to close) doesn't hold the update up; a later start tidies it.
  {
    FreshCopy(old_tree, dir);
    UpdateControl c = quick;
    c.fault = [](std::string_view point, std::string_view) { return point == "finish-delete"; };
    Check(RunAll(dir, in, c).empty() && fs::exists(dir / "FM4ever-Setup.exe.fm4old", ec) && GameCodeStampMatches(dir, "0.5.0", 1),
          "update: complete, with an .fm4old file still held");
    UpdateJournal j;
    bool exists = false;
    Check(ReadUpdateJournal(dir, j, &exists, &why) && j.state == UpdateState::kDone, "update: the journal stays, at done, to try again");
    Check(Settle(dir, quick).empty() && WhichVersion(dir, old_tree, new_tree, &w) == 'n', "update: the next start deletes it (" + w + ")");
  }
  // An fm4.toml the player edited is kept.
  FreshCopy(old_tree, dir);
  PutFile(dir / "fm4.toml", "the player's own edit");
  Check(RunAll(dir, in, quick).empty() && GetFile(dir / "fm4.toml") == "NEW settings" && GetFile(dir / "fm4.toml.old") == "the player's own edit",
        "update: an edited fm4.toml is replaced, the edit kept as fm4.toml.old");
  // An install from before lists: only the retired names go, nothing else unknown.
  FreshCopy(old_tree, dir);
  fs::remove(dir / "release.json", ec);
  fs::remove(dir / "release.json.sig", ec);
  Check(RunAll(dir, in, quick).empty() && fs::exists(dir / "oldpkg" / "deep" / "gone.dll", ec) && !fs::exists(dir / "python" / "old_mod.py", ec) &&
            GetFile(dir / "release.json") == ListText(spec, "", 0),
        "update: with no installed list, only the retired names are removed, and it gets a list");
  // A damaged installed list is no list: never a reason to remove anything.
  FreshCopy(old_tree, dir);
  PutFile(dir / "release.json", "{\"files\":[{\"path\":\"fm4.user.toml\"}]}");
  Check(RunAll(dir, in, quick).empty() && GetFile(dir / "fm4.user.toml") == GetFile(old_tree / "fm4.user.toml"), "update: a damaged installed list removes nothing");
  // An installed list that names the player's files can't reach them.
  FreshCopy(old_tree, dir);
  {
    std::string list = GetFile(dir / "release.json");
    const size_t at = list.find("\"files\": [\n");
    list.insert(at + 11, "    {\"path\":\"fm4.user.toml\",\"size\":1,\"sha256\":\"" + std::string(64, '0') + "\",\"exec\":false,\"replace\":\"changed\"},\n");
    PutFile(dir / "release.json", list);
    Check(RunAll(dir, in, quick).empty() && GetFile(dir / "fm4.user.toml") == GetFile(old_tree / "fm4.user.toml"), "update: a tampered installed list can't remove the player's files");
  }
  // A read-only file in the way, and an old .fm4old left by an earlier update.
  FreshCopy(old_tree, dir);
  PutFile(dir / "rexruntime.dll.fm4old", "left from before");
  fs::permissions(dir / "rexruntime.dll.fm4old", fs::perms::owner_write, fs::perm_options::remove, ec);
  fs::permissions(dir / "python" / "old_mod.py", fs::perms::owner_write, fs::perm_options::remove, ec);
  fs::permissions(dir / "FM4ever.exe", fs::perms::owner_write, fs::perm_options::remove, ec);
  Check(RunAll(dir, in, quick).empty(), "update: read-only files and a leftover .fm4old don't stop it");
  Check(WhichVersion(dir, old_tree, new_tree, &w) == 'n', "update: read-only files: the new version, complete (" + w + ")");
  // Tampered data with the right size: refused while staging, nothing changed.
  {
    Spec bad = NewSpec();
    bad.zip_instead["rexruntime.dll"] = "XXX runtime";
    Made m = MakeRelease(base / "zips" / "tampered.zip", bad, k);
    FreshCopy(old_tree, dir);
    const std::string r = RunAll(dir, InputOf(m, k), quick);
    Check(r.rfind("stage:", 0) == 0, "update refused: a changed file in the zip, while staging (" + r + ")");
    Check(WhichVersion(dir, old_tree, new_tree, &w) == 'o', "update refused: the install is as it was (" + w + ")");
  }
  // Cancelled while staging: nothing changed.
  {
    FreshCopy(old_tree, dir);
    std::atomic<bool> stop{true};
    UpdateControl c = quick;
    c.cancel = &stop;
    const std::string r = RunAll(dir, in, c);
    Check(r.rfind("stage:", 0) == 0, "update: cancelled (" + r + ")");
    Check(WhichVersion(dir, old_tree, new_tree, &w) == 'o', "update: cancelled: the install is as it was (" + w + ")");
  }
  // A staged file changed before the swap: nothing moves.
  {
    FreshCopy(old_tree, dir);
    UpdateLock lock;
    lock.Acquire(dir, 0, &why);
    CheckedRelease rel;
    CheckReleaseZip(in, rel, &why);
    UpdatePlan plan;
    PlanUpdate(dir, rel, plan, quick, &why);
    StageUpdate(lock, dir, rel, "0.4.0", plan, quick, &why);
    PutFile(dir / ".fm4update" / "staging" / "FM4ever.exe", "NEW gamf");
    const UpdateResult r = SwapUpdate(lock, dir, quick);
    Check(r.outcome == UpdateOutcome::kNothingChanged, "update refused: a staged file changed after its check (" + r.error + ")");
    lock.Release();
    Check(WhichVersion(dir, old_tree, new_tree, &w) == 'o', "update refused: the install is as it was (" + w + ")");
  }

  // Two setups can't update at once; the second gets in when the first is done.
  {
    FreshCopy(old_tree, dir);
    UpdateLock a, b;
    Check(a.Acquire(dir, 0, &why) && a.held(), "lock: the first setup holds it");
    Check(!b.Acquire(dir, 0, &why) && b.busy() && !b.held(), "lock: a second setup is told it is busy (" + why + ")");
    const auto start = std::chrono::steady_clock::now();
    Check(!b.Acquire(dir, 150, &why) && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(100), "lock: it waits when told to");
    const std::string r = RunAll(dir, in, quick);
    Check(r.rfind("lock:", 0) == 0, "lock: a whole update is refused while it is held (" + r + ")");
    CheckedRelease rel;
    CheckReleaseZip(in, rel, &why);
    UpdatePlan plan;
    PlanUpdate(dir, rel, plan, quick, &why);
    Check(!StageUpdate(b, dir, rel, "0.4.0", plan, quick, &why), "lock: staging needs the lock");
    Check(SwapUpdate(b, dir, quick).outcome == UpdateOutcome::kNothingChanged, "lock: the swap needs the lock");
    Check(FinishUpdate(b, dir, quick).outcome == UpdateOutcome::kNoUpdate, "lock: finishing needs the lock");
    Check(!CompleteUpdate(b, dir, KitOf(dir), quick, &why), "lock: completing needs the lock");
    a.Release();
    Check(!fs::exists(dir / ".fm4update", ec), "lock: the folder goes with it");
    Check(b.Acquire(dir, 0, &why) && b.held(), "lock: the next setup gets it");
  }
  // A development copy, and a journal that is damaged or names what it may not.
  {
    const fs::path dev = base / "dev";
    PutFile(dev / "fm4.toml", "game_data_root = \"C:/somewhere/disc1\"\n");
    Check(!UpdatePreflight(ResolveLayout(dev)).empty(), "preflight: a development copy is refused");
    Check(!ResolveLayout(dev).require_game_stamp, "layout: the game-code check is off unless the config says so");
    PutFile(dev / "fm4.toml", "game_data_root = \"C:/somewhere/disc1\"\nfm4_require_game_stamp = true\n");
    Check(ResolveLayout(dev).require_game_stamp && ResolveLayout(dev).from_config, "layout: a package with a folder set by hand still asks for the stamp");
    PutFile(dev / "fm4.user.toml", "fm4_require_game_stamp = false\n");
    Check(!ResolveLayout(dev).require_game_stamp, "layout: the player's settings file wins, as in the game");
    FreshCopy(old_tree, dir);
    Check(UpdatePreflight(ResolveLayout(dir)).empty(), "preflight: a portable install is fine");
    auto journal_case = [&](const std::string& what, const std::string& text) {
      FreshCopy(old_tree, dir);
      PutFile(dir / ".fm4update" / "journal.json", text);
      UpdateLock lock;
      lock.Acquire(dir, 0, &why);
      const UpdateResult r = RecoverUpdate(lock, dir, quick);
      Check(r.outcome == UpdateOutcome::kDamaged, "journal refused: " + what + " (" + r.error + ")");
      lock.Release();
      fs::remove_all(dir / ".fm4update", ec);
      Check(WhichVersion(dir, old_tree, new_tree, &w) == 'o', "journal refused: nothing touched: " + what + " (" + w + ")");
    };
    journal_case("damaged", "{ not json");
    const std::string hdr = "{\"state\":\"swapping\",\"from\":\"0.4.0\",\"to\":\"0.5.0\",\"actions\":[";
    const std::string sha(64, 'a');
    journal_case("it names a save", hdr + "{\"kind\":\"remove\",\"path\":\"user/E000123456789ABC/4D530910/00000001/ForzaProfile/a\",\"sha256\":\"\",\"size\":0,\"keep_old\":false}]}");
    journal_case("it names settings", hdr + "{\"kind\":\"replace\",\"path\":\"fm4.user.toml\",\"sha256\":\"" + sha + "\",\"size\":0,\"keep_old\":false}]}");
    journal_case("it leaves the folder", hdr + "{\"kind\":\"remove\",\"path\":\"../outside.txt\",\"sha256\":\"\",\"size\":0,\"keep_old\":false}]}");
    journal_case("an unknown state", "{\"state\":\"maybe\",\"from\":\"0.4.0\",\"to\":\"0.5.0\",\"actions\":[]}");
    journal_case("stamp replaced", hdr + "{\"kind\":\"replace\",\"path\":\"gamecode.stamp\",\"sha256\":\"" + sha + "\",\"size\":0,\"keep_old\":false}]}");
  }
  // A folder that can't be written: refused cleanly before anything happens.
  {
    FreshCopy(old_tree, dir);
    const std::string quoted = "\"" + PathToUtf8(dir) + "\"";
#ifdef _WIN32
    const std::string deny = "icacls " + quoted + " /deny *S-1-1-0:(AD,WD,DC,WA) >nul";
    const std::string undo = "icacls " + quoted + " /remove:d *S-1-1-0 >nul";
    const bool set = std::system(("cmd /c \"" + deny + "\"").c_str()) == 0;
#else
    const std::string undo = "chmod 755 " + quoted;
    const bool set = std::system(("chmod 555 " + quoted).c_str()) == 0;
#endif
    Check(set, "read-only folder: set up");
    const std::string pre = UpdatePreflight(ResolveLayout(dir));
    Check(!pre.empty(), "read-only folder: preflight refuses it (" + pre + ")");
    UpdateLock lock;
    Check(!lock.Acquire(dir, 0, &why) && !lock.busy(), "read-only folder: the lock says so, not 'busy' (" + why + ")");
    const std::string r = RunAll(dir, in, quick);
    Check(r.rfind("lock:", 0) == 0, "read-only folder: the update stops at once (" + r + ")");
#ifdef _WIN32
    std::system(("cmd /c \"" + undo + "\"").c_str());
#else
    std::system(undo.c_str());
#endif
    Check(WhichVersion(dir, old_tree, new_tree, &w) == 'o', "read-only folder: nothing changed (" + w + ")");
  }

  // A power cut at every step of the whole update, and again at every step of the recovery that follows.
  {
    size_t cuts = 0, as_old = 0, as_new = 0, nested = 0;
    std::map<int, size_t> states;  // cuts by the journal's state they left
    std::string first_bad;
    auto judge = [&](const std::string& where) {
      std::string wrong;
      const char v = WhichVersion(dir, old_tree, new_tree, &wrong);
      if (v == 'o') ++as_old;
      if (v == 'n') ++as_new;
      if (!v && first_bad.empty()) first_bad = where + ": " + wrong;
    };
    for (int n = 0;; ++n) {
      FreshCopy(old_tree, dir);
      int calls = 0;
      UpdateControl c = quick;
      c.fault = [&](std::string_view, std::string_view) {
        if (calls++ == n) throw PowerCut{};
        return false;
      };
      bool cut = false;
      std::string done;
      try {
        done = RunAll(dir, in, c);
      } catch (const PowerCut&) {
        cut = true;
      }
      if (!cut) {
        Check(done.empty(), "power cut: past the last step, the update simply works (" + done + ")");
        break;
      }
      ++cuts;
      {
        UpdateJournal seen;
        bool exists = false;
        std::string ignored;
        if (ReadUpdateJournal(dir, seen, &exists, &ignored)) ++states[int(seen.state)];
      }
      const fs::path after = base / "after-cut";
      FreshCopy(dir, after);
      if (const std::string s = Settle(dir, quick); !s.empty() && first_bad.empty()) first_bad = "cut " + std::to_string(n) + ": " + s;
      judge("cut " + std::to_string(n));
      // Again, cut during the recovery too: every third cut point, which still lands on each kind of step.
      if (n % 3 == 0) {
        for (int m = 0; m < 200; ++m) {
          FreshCopy(after, dir);
          int calls2 = 0;
          UpdateControl c2 = quick;
          c2.fault = [&](std::string_view, std::string_view) {
            if (calls2++ == m) throw PowerCut{};
            return false;
          };
          bool cut2 = false;
          try {
            Settle(dir, c2);
          } catch (const PowerCut&) {
            cut2 = true;
          }
          if (!cut2) break;
          ++nested;
          if (const std::string s = Settle(dir, quick); !s.empty() && first_bad.empty()) first_bad = "cut " + std::to_string(n) + "/" + std::to_string(m) + ": " + s;
          judge("cut " + std::to_string(n) + "/" + std::to_string(m));
        }
      }
    }
    Check(cuts >= 30, "power cut: tried at " + std::to_string(cuts) + " steps, and " + std::to_string(nested) + " more during recovery");
    Check(first_bad.empty(), "power cut: always the complete old or the complete new version, file by file (" + std::to_string(as_old) +
                                 " old, " + std::to_string(as_new) + " new) " + first_bad);
    Check(as_old > 0 && as_new > 0, "power cut: both ways were seen");
    std::string by_state;
    for (const auto& [state, count] : states) by_state += " " + std::to_string(state) + ":" + std::to_string(count);
    Check(states.size() == 6, "power cut: at each of the journal's six states, downloading to done (cuts per state:" + by_state + ")");
  }

  // A failure at every step, and again a way back that fails too.
  {
    size_t fails = 0, rolled = 0, as_old = 0, as_new = 0, stuck = 0;
    std::string first_bad;
    for (int n = 0;; ++n) {
      FreshCopy(old_tree, dir);
      int calls = 0;
      bool fired = false;
      UpdateControl c = quick;
      c.fault = [&](std::string_view, std::string_view) {
        if (calls++ != n) return false;
        fired = true;
        return true;
      };
      const std::string done = RunAll(dir, in, c);
      if (!fired) {
        Check(done.empty(), "failure: past the last step, the update simply works (" + done + ")");
        break;
      }
      ++fails;
      if (done.rfind("swap:", 0) == 0) ++rolled;
      if (const std::string s = Settle(dir, quick); !s.empty() && first_bad.empty()) first_bad = "failure " + std::to_string(n) + ": " + s;
      std::string wrong;
      const char v = WhichVersion(dir, old_tree, new_tree, &wrong);
      if (v == 'o') ++as_old;
      if (v == 'n') ++as_new;
      if (!v && first_bad.empty()) first_bad = "failure " + std::to_string(n) + ": " + wrong;
    }
    Check(fails >= 30, "failure: tried at " + std::to_string(fails) + " steps");
    Check(first_bad.empty(), "failure: always the complete old or new version, file by file (" + std::to_string(as_old) + " old, " +
                                 std::to_string(as_new) + " new, " + std::to_string(rolled) + " in the swap) " + first_bad);
    Check(rolled >= 10, "failure: the swap's failures were seen");

    // Each rename of the swap fails, and everything of the way back is blocked: the journal stays, the game stays
    // locked (no stamp is back while files are out), and a later start finishes going back.
    for (int n = 0;; ++n) {
      FreshCopy(old_tree, dir);
      int swaps = 0;
      bool fired = false;
      UpdateControl c = quick;
      c.fault = [&](std::string_view point, std::string_view) {
        if (point == "swap-to-old" || point == "swap-to-new") {
          if (swaps++ == n) {
            fired = true;
            return true;
          }
          return false;
        }
        return fired && (point == "rollback-delete" || point == "rollback-rename");
      };
      const std::string done = RunAll(dir, in, c);
      if (!fired) break;
      UpdateJournal j;
      bool exists = false;
      ReadUpdateJournal(dir, j, &exists, &why);
      const bool moved = swaps > 1;  // the first rename's failure leaves nothing to go back
      if (moved && (!exists || j.state != UpdateState::kSwapping)) {
        if (first_bad.empty()) first_bad = "blocked " + std::to_string(n) + ": the journal didn't stay";
      }
      if (moved) ++stuck;
      // Still blocked on the next start: it says so, and changes nothing more.
      {
        UpdateLock lock;
        lock.Acquire(dir, 0, &why);
        const UpdateResult r = RecoverUpdate(lock, dir, c);
        if (moved && (r.outcome != UpdateOutcome::kCouldNotGoBack || r.blocked.empty())) {
          if (first_bad.empty()) first_bad = "blocked " + std::to_string(n) + ": recovery said something else";
        }
      }
      if (const std::string s = Settle(dir, quick); !s.empty() && first_bad.empty()) first_bad = "blocked " + std::to_string(n) + ": " + s;
      std::string wrong;
      if (WhichVersion(dir, old_tree, new_tree, &wrong) != 'o' && first_bad.empty()) first_bad = "blocked " + std::to_string(n) + ": " + wrong;
    }
    Check(stuck >= 10, "could not go back: tried at " + std::to_string(stuck) + " points");
    Check(first_bad.empty(), "could not go back: says so, keeps the journal, and a later start ends in the complete old version " + first_bad);
  }
}

// The move into bin\ (fm4setup::BinFolder): a flat install (0.4.12 and older, everything at the top of the
// folder) updated to a release that has bin\. The older setup applies the list, the new one finishes: afterwards the game
// code is in bin\ and stamped there, and nothing of the flat layout is left at the top, where it could load ahead of
// bin\'s. The release's own files go by the installed list's diff, or with no list by its retired names; the game code,
// which no list names, is moved.
static void FlatToBinTests(const fs::path& base) {
  const Key k = MakeKey(2);
  std::error_code ec;
  const fs::path old_tree = base / "flat-old", new_tree = base / "flat-new", dir = base / "flat";
  // OldFiles has inventory.json at the top already; the flat layout's DLLs and key list beside it.
  MakeOldInstall(old_tree, k, {{"rexgpu-xenos.dll", "old plugin"}, {"sl.interposer.dll", "old interposer"},
                               {"amd_fidelityfx_loader_dx12.dll", "the loader"}, {"pipeline-keys.fm4pkey", "old keys"}});
  Spec s = NewSpec();
  for (SpecFile& f : s.files) {
    if (f.path == "inventory.json") f.path = "bin/inventory.json";
  }
  s.files.push_back({"bin/rexgpu-xenos.dll", "NEW plugin"});
  s.files.push_back({"bin/sl.interposer.dll", "NEW interposer"});
  s.files.push_back({"bin/amd_fidelityfx_loader_dx12.dll", "the loader"});  // the same bytes in a new place
  s.files.push_back({"bin/pipeline-keys.fm4pkey", "NEW keys"});
  // As the release's list of retired files has them.
  for (const char* r : {"rexgpu-xenos.dll", "sl.interposer.dll", "amd_fidelityfx_loader_dx12.dll", "pipeline-keys.fm4pkey", "inventory.json"}) {
    s.retired.push_back(r);
  }
  MakeNewInstall(new_tree, old_tree, s, k);
  const Made made = MakeRelease(base / "zips" / "flat.zip", s, k);
  const ReleaseCheckInput in = InputOf(made, k);
  UpdateControl quick;
  quick.rename_tries = 1;
  quick.delete_tries = 1;
  const auto top_clean = [&](const std::string& what) {
    std::string left;
    for (const char* n : {"rexgpu-xenos.dll", "sl.interposer.dll", "amd_fidelityfx_loader_dx12.dll", "pipeline-keys.fm4pkey", "inventory.json",
                          "gamecode.stamp", "fm4_game.dll", "fm4_XMediaFacade_default.dll", "fm4_SpeechFacade_default.dll"}) {
      if (fs::exists(dir / n, ec)) left += std::string(" ") + n;
    }
    Check(left.empty(), what + ": nothing of the flat layout left at the top" + (left.empty() ? "" : " (" + left + " )"));
    bool in_bin = GameCodeStampMatches(dir, "0.5.0", 1);
    for (const char* d : kDlls) in_bin = in_bin && GetFile(dir / "bin" / d) == std::string("built ") + d;
    Check(in_bin, what + ": the game code in bin\\, the same files, stamped there");
  };
  std::string w;
  FreshCopy(old_tree, dir);
  {
    UpdateLock lock;
    std::string why;
    CheckedRelease rel;
    UpdatePlan plan;
    Check(lock.Acquire(dir, 0, &why) && CheckReleaseZip(in, rel, &why) && PlanUpdate(dir, rel, plan, quick, &why), "flat to bin\\: planned: " + why);
    std::set<std::string> removed;
    for (const UpdateAction& a : plan.actions) {
      if (a.kind == UpdateAction::Kind::kRemove) removed.insert(a.path);
    }
    Check(removed.count("gamecode.stamp") && removed.count("rexgpu-xenos.dll") && removed.count("inventory.json") && !removed.count("fm4_game.dll"),
          "flat to bin\\: the plan takes the flat stamp and the program's DLLs aside, never the game code");
  }
  Check(RunAll(dir, in, quick).empty() && WhichVersion(dir, old_tree, new_tree, &w) == 'n', "flat to bin\\: the new version, complete (" + w + ")");
  top_clean("flat to bin\\");
  // An install with no list of its own (a tester zip's): the release's retired names clear the top alone.
  FreshCopy(old_tree, dir);
  fs::remove(dir / "release.json", ec);
  fs::remove(dir / "release.json.sig", ec);
  Check(RunAll(dir, in, quick).empty() && GetFile(dir / "bin" / "rexgpu-xenos.dll") == "NEW plugin", "flat to bin\\, no installed list: the update goes through");
  top_clean("flat to bin\\, no installed list");
  // The next update, bin\ to bin\: the stamp taken aside first is bin\'s.
  {
    Spec next = s;
    next.version = "0.6.0";
    for (SpecFile& f : next.files) {
      if (f.path == "bin/rexgpu-xenos.dll") f.data = "NEWER plugin";
    }
    const Made m2 = MakeRelease(base / "zips" / "flat-next.zip", next, k);
    ReleaseCheckInput in2 = InputOf(m2, k);
    in2.installed_version = "0.5.0";
    FreshCopy(new_tree, dir);
    UpdateLock lock;
    std::string why;
    CheckedRelease rel;
    UpdatePlan plan;
    Check(lock.Acquire(dir, 0, &why) && CheckReleaseZip(in2, rel, &why) && PlanUpdate(dir, rel, plan, quick, &why) &&
              !plan.actions.empty() && plan.actions.front().path == "bin/gamecode.stamp" &&
              plan.actions.front().kind == UpdateAction::Kind::kRemove,
          "bin\\ to bin\\: the stamp in bin\\ is taken aside first (" + why + ")");
    lock.Release();
    Check(RunAll(dir, in2, quick).empty() && GameCodeStampMatches(dir, "0.6.0", 1) && GetFile(dir / "bin" / "rexgpu-xenos.dll") == "NEWER plugin",
          "bin\\ to bin\\: complete, stamped");
  }
  // MoveFlatGameCode alone: bin\'s own copy wins over a flat one, and doing it again changes nothing.
  {
    const fs::path m = base / "move";
    fs::remove_all(m, ec);
    for (const char* d : kDlls) PutFile(m / d, std::string("flat ") + d);
    PutFile(m / "gamecode.stamp", "fm4ever_version=0.4.12\n");
    PutFile(m / "bin" / "fm4_game.dll", "bin's own");
    Check(MoveFlatGameCode(m, quick), "move: done");
    bool ok = GetFile(m / "bin" / "fm4_game.dll") == "bin's own" && !fs::exists(m / "gamecode.stamp", ec) && !fs::exists(m / "bin" / "gamecode.stamp", ec);
    for (const char* d : kDlls) ok = ok && !fs::exists(m / d, ec);
    for (const char* d : {kDlls[1], kDlls[2]}) ok = ok && GetFile(m / "bin" / d) == std::string("flat ") + d;
    Check(ok, "move: the flat DLLs into bin\\ (bin\\'s own kept), the flat stamp deleted, none left at the top");
    Check(MoveFlatGameCode(m, quick) && GetFile(m / "bin" / "fm4_game.dll") == "bin's own", "move: again, nothing to do");
  }
}

// ----: the game and setup decide the game code by one rule (fm4setup/game_version.h, game_code_stamp.h) ----

// A made-up FM4ever.exe that carries the info FM4ever.exe carries for setup (fm4\src\fm4_app.cpp).
static std::string GameExe(const std::string& version, int form = 2) {
  return std::string("MZ a made-up game ") + FM4SETUP_GAME_INFO_PREFIX + "version=" + version + ";stamp=" +
         std::to_string(form) + "; the rest of it";
}

// An install with the kit and its DLLs in place (the kit's hashes, ExpectedJson), the game as given, no stamp.
static void MakeCodeInstall(const fs::path& dir, const std::string& exe, const std::string& release_version,
                            const std::string& kit_version) {
  std::error_code ec;
  fs::remove_all(dir, ec);
  PutFile(dir / kGameExeName, exe);
  if (!release_version.empty()) PutFile(dir / "release.json", "{\"version\":\"" + release_version + "\",\"files\":[]}");
  PutFile(dir / "gamebuild" / "expected.json", ExpectedJson());
  if (!kit_version.empty()) PutFile(dir / "gamebuild" / "version.txt", kit_version + "\n");
  for (const std::string& d : HostDlls()) PutFile(GameCodeFolder(dir) / d, "built " + d);
}

static void GameVersionTests(const fs::path& base) {
  std::error_code ec;
  const std::string prefix = FM4SETUP_GAME_INFO_PREFIX;
  // The info in the game's file.
  {
    InstalledGame g;
    Check(FindGameInfo("junk " + prefix + "version=0.7.1;stamp=2;tail", g) && g.version == "0.7.1" && g.stamp_form == 2,
          "game info: the version and the stamp's form");
    g = {};
    Check(FindGameInfo(prefix + std::string(1, '\0') + "x" + prefix + "version=0.8.0;stamp=3;", g) && g.version == "0.8.0" &&
              g.stamp_form == 3,
          "game info: the prefix alone (a reader's own text) is passed over for the real one");
    Check(!FindGameInfo(prefix + "version=0.8.0;stamp=;", g) && !FindGameInfo(prefix + "version=;stamp=2;", g) &&
              !FindGameInfo(prefix + "version=0.8.0;stamp=2", g) && !FindGameInfo("no info at all", g),
          "game info: malformed or none: nothing");
    // Across the seam of the 4 MB pieces the file is read in.
    std::string big((4u << 20) - 5, 'x');  // the prefix's first 5 bytes in the first piece, the rest in the next
    big += prefix + "version=0.9.1;stamp=2;";
    big += std::string(1000, 'y');
    PutFile(base / "seam.exe", big);
    g = {};
    Check(ReadGameInfo(base / "seam.exe", g) && g.version == "0.9.1", "game info: read across the seam of two pieces");
    PutFile(base / "seam.exe", std::string(9u << 20, 'z'));
    const auto t0 = std::chrono::steady_clock::now();
    Check(!ReadGameInfo(base / "seam.exe", g), "game info: a file without it");
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  (a 9 MB file without the game's info: scanned in %.1f ms)\n", ms);
  }
  // Which game: its file first, then (Windows) its version resource, then release.json.
  const fs::path dir = base / "game_version";
  {
    MakeCodeInstall(dir, GameExe("0.7.0"), "0.4.12", "");
    InstalledGame g = ReadInstalledGame(dir);
    Check(g.version == "0.7.0" && g.stamp_form == 2, "the installed game: its own file says (" + g.version + ", " + g.from + ")");
    MakeCodeInstall(dir, "old game", "0.4.12", "");
    g = ReadInstalledGame(dir);
    Check(g.version == "0.4.12" && g.stamp_form == 1, "the installed game: a game from earlier, by release.json (" + g.version + ")");
    fs::remove(dir / kGameExeName, ec);
    Check(ReadInstalledGame(dir).version.empty(), "the installed game: no game, no version (release.json alone doesn't count)");
#ifdef _WIN32
    // A real program with a version resource and no info: FM4ever 0.4.12's case.
    const char* sys = std::getenv("SystemRoot");
    const fs::path kernel = fs::path(sys ? sys : "C:\\Windows") / "System32" / "kernel32.dll";
    fs::remove(dir / "release.json", ec);
    if (fs::copy_file(kernel, dir / kGameExeName, fs::copy_options::overwrite_existing, ec)) {
      g = ReadInstalledGame(dir);
      Check(!g.version.empty() && g.version.rfind("10.", 0) == 0 && g.stamp_form == 1,
            "the installed game: a Windows exe's version resource (" + g.version + ", " + g.from + ")");
    } else {
      Check(false, "the installed game: copying kernel32.dll for the version resource: " + ec.message());
    }
#endif
    PutFile(dir / "gamebuild" / "version.txt", "0.7.0\r\n");
    Check(ReadKitVersion(dir) == "0.7.0", "the kit's version");
    PutFile(dir / "gamebuild" / "version.txt", "not a version!\n");
    Check(ReadKitVersion(dir).empty(), "the kit's version: nonsense reads as none");
  }
  // The versions against each other.
  Check(CompareInstall("0.4.12", "0.7.0", "") == VersionMix::kGameOlder, "mix: setup newer than the game");
  Check(CompareInstall("0.7.1", "0.7.0", "0.7.1") == VersionMix::kGameNewer, "mix: the game newer than setup");
  Check(CompareInstall("0.7.0", "0.7.0", "0.7.0") == VersionMix::kNone && CompareInstall("0.7.0", "0.7.0", "") == VersionMix::kNone,
        "mix: all the same, or the kit not saying");
  Check(CompareInstall("0.7.1", "0.7.1", "0.7.0") == VersionMix::kKitOther, "mix: the kit of another version than the game");
  // The stamp's forms: form 2 names the kit, so game code left from another kit is refused.
  {
    MakeCodeInstall(dir, GameExe("0.7.0"), "", "0.7.0");
    std::string why, text;
    Check(WriteGameCodeStamp(dir, "0.7.0", &why) && GameCodeStampMatches(dir, "0.7.0") && !GameCodeStampMatches(dir, "0.7.0", 1),
          "stamp form 2: written and matched; form 1 is another text");
    Check(GameCodeStampText(dir, "0.7.0", text) && text.find("\nkit=") != std::string::npos, "stamp form 2: a kit= line");
    PutFile(dir / "gamebuild" / "expected.json", ExpectedJson() + " ");
    Check(!GameCodeStampMatches(dir, "0.7.0"), "stamp form 2: a new kit beside the old game code: refused, whatever the DLLs' sizes");
    Check(WriteGameCodeStamp(dir, "0.7.0", &why, 1) && GameCodeStampMatches(dir, "0.7.0", 1) && !GameCodeStampMatches(dir, "0.7.0"),
          "stamp form 1: as FM4ever 0.4.12 reads it");
    fs::remove(dir / "gamebuild" / "expected.json", ec);
    Check(!GameCodeStampMatches(dir, "0.7.0") && !WriteGameCodeStamp(dir, "0.7.0", &why), "stamp form 2: no kit, no stamp");
  }
  // Game 0.4.12 (no info: form 1), setup 0.7.0 copied in alone, the kit of no
  // stated version with its DLLs built, and the stamp setup 0.7.0 wrote with its own version.
  {
    MakeCodeInstall(dir, "old game", "0.4.12", "");
    std::string why;
    WriteGameCodeStamp(dir, "0.7.0", &why, 1);
    Check(!GameCodeStampMatches(dir, "0.4.12", 1) && GameCodeStampMatches(dir, "0.7.0", 1),
          "the player's install: the game refuses the stamp the old setup called right");
    const InstalledGame game = ReadInstalledGame(dir);
    const GameCodeCheck c = CheckGameCode(dir, KitOf(dir), game, "0.7.0", true, true);
    Check(c.stamp_written && c.facts.game_accepts && GameCodeStampMatches(dir, "0.4.12", 1),
          "setup newer than the game: the stamp is written for the game's version, and the game's own check passes");
    Check(c.mix == VersionMix::kGameOlder, "setup newer than the game: seen, for the banner");
    GameCodeFacts f = c.facts;
    f.game_files_in = true;
    Check(NextForGameCode(f) == GameCodeNext::kNothing, "setup newer than the game: started by the game, it plays now");
  }
  // The game newer than setup: its own version and form, from its file.
  {
    MakeCodeInstall(dir, GameExe("0.7.1"), "0.7.1", "0.7.1");
    const GameCodeCheck c = CheckGameCode(dir, KitOf(dir), ReadInstalledGame(dir), "0.7.0", true, true);
    Check(c.stamp_written && c.facts.game_accepts && GameCodeStampMatches(dir, "0.7.1") && !GameCodeStampMatches(dir, "0.7.0"),
          "the game newer than setup: stamped for the game's version and form");
    Check(c.mix == VersionMix::kGameNewer, "the game newer than setup: seen, for the banner");
  }
  // The kit of another version than the game (setup and the kit copied in, the game not): nothing from it fits.
  {
    MakeCodeInstall(dir, GameExe("0.7.1"), "", "0.7.0");
    const GameCodeCheck c = CheckGameCode(dir, KitOf(dir), ReadInstalledGame(dir), "0.7.0", true, true);
    Check(!c.stamp_written && !c.facts.kit_fits && !c.facts.game_accepts && !fs::exists(GameCodeFolder(dir) / kGameCodeStampName, ec),
          "the kit of another version: no stamp for its game code");
    GameCodeFacts f = c.facts;
    f.game_files_in = true;
    Check(NextForGameCode(f) == GameCodeNext::kProgramFiles && c.mix == VersionMix::kKitOther,
          "the kit of another version: FM4ever's own files are what to fix, never a build");
  }
  // Game code that isn't the kit's (a new FM4ever copied over, bin\ kept): its old stamp goes, so the game refuses it too.
  {
    MakeCodeInstall(dir, GameExe("0.7.0"), "", "0.7.0");
    std::string why;
    WriteGameCodeStamp(dir, "0.7.0", &why);
    PutFile(GameCodeFolder(dir) / HostDlls()[0], "built by another kit, the same size!");
    const GameCodeCheck c = CheckGameCode(dir, KitOf(dir), ReadInstalledGame(dir), "0.7.0", true, true);
    Check(c.stamp_removed && !c.facts.game_accepts && !c.facts.dlls_ok, "not the kit's: the stamp removed, the game refuses as setup does");
    GameCodeFacts f = c.facts;
    f.game_files_in = true;
    Check(NextForGameCode(f) == GameCodeNext::kMake, "not the kit's: started by the game, setup makes the game code");
    f.game_files_in = false;
    Check(NextForGameCode(f) == GameCodeNext::kGameFiles, "not the kit's, Disc 1 not installed: the game files first");
    // A development copy (no writes): nothing touched; a game that doesn't check has nothing to pass.
    MakeCodeInstall(dir, GameExe("0.7.0"), "", "0.7.0");
    const GameCodeCheck dev = CheckGameCode(dir, KitOf(dir), ReadInstalledGame(dir), "0.7.0", false, false);
    Check(!dev.stamp_written && dev.facts.game_accepts && !fs::exists(GameCodeFolder(dir) / kGameCodeStampName, ec),
          "a development copy: no stamp written, its game doesn't check");
    // An update half-done: its journal's, not touched here.
    PutFile(dir / ".fm4update" / "journal.json", "{}");
    const GameCodeCheck mid = CheckGameCode(dir, KitOf(dir), ReadInstalledGame(dir), "0.7.0", true, true);
    Check(!mid.stamp_written && !mid.facts.game_accepts, "an update half-done: no stamp until the update completes it");
  }
  // The game-sent start, by the rule. Every state of the facts: setup
  // says there is nothing to do only when the game's own check passes
  // and its code loaded; else it makes the game code, asks for the game
  // files, or names FM4ever's own files (or the stamp it couldn't save).
  {
    bool ok = true;
    for (int bits = 0; bits < 128; ++bits) {
      GameCodeFacts f;
      f.game_accepts = bits & 1;
      f.kit_ok = bits & 2;
      f.kit_fits = bits & 4;
      f.dlls_ok = bits & 8;
      f.game_files_in = bits & 16;
      f.load_failed = bits & 32;
      f.made_since = bits & 64;
      const GameCodeNext n = NextForGameCode(f);
      const bool game_refuses = !f.game_accepts || (f.load_failed && !f.made_since);
      ok = ok && (game_refuses ? n != GameCodeNext::kNothing : n == GameCodeNext::kNothing);
      // Making the game code is only offered when it can be made and would fit.
      if (n == GameCodeNext::kMake) ok = ok && f.kit_ok && f.kit_fits && !f.dlls_ok && f.game_files_in;
    }
    Check(ok, "the game-sent start: never nothing to do while the game would refuse; never a build that can't help");
    GameCodeFacts f{.game_accepts = true, .kit_ok = true, .kit_fits = true, .dlls_ok = true, .game_files_in = true, .load_failed = true};
    Check(NextForGameCode(f) == GameCodeNext::kProgramFiles, "the game-sent start: the game's code wouldn't load though it is the kit's: FM4ever's own files");
    f.dlls_ok = false;
    Check(NextForGameCode(f) == GameCodeNext::kMake, "the game-sent start: fm4_game.dll missing: made");
    // (the player's Deck run): setup made the game code itself after the game's start (Linux's build at the first
    // look), so the game's is about the replaced files: ready to play, not.
    f.dlls_ok = true;
    f.made_since = true;
    Check(NextForGameCode(f) == GameCodeNext::kNothing, "the game-sent start: setup made the game code since: it plays now");
    f.game_accepts = false;
    Check(NextForGameCode(f) == GameCodeNext::kStampFailed, "the game-sent start: made since, but the stamp isn't right: the stamp");
  }
  fs::remove_all(dir, ec);
  fs::remove(base / "seam.exe", ec);
}

static void Run(const fs::path& repo, const fs::path& scratch) {
  const fs::path base = scratch / "release_update";
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  NameTests(repo);
  ListTests();
  CheckTests(base);
  FlowTests(base);
  FlatToBinTests(base);
  fs::remove_all(base, ec);
}

}  // namespace update_tests

// ---- The download (fm4setup/https_download.h, release_download.h): a scripted transport, no network ----

namespace download_tests {

using update_tests::Key;
using update_tests::Made;
using update_tests::PowerCut;

const char* const kRepo = "github.com/fm4ever/fm4ever";
const char* const kDownloads = "https://github.com/fm4ever/fm4ever/releases/download/";

// One scripted reply.
struct Script {
  DownloadStatus open = DownloadStatus::kOk;  // not kOk: the request fails with this, before any reply
  int status = 200;
  std::string location, content_length;
  std::vector<std::string> chunks;
  DownloadStatus after = DownloadStatus::kOk;  // what the read after the last chunk gives
  bool stall = false;                          // that read blocks until the cancel, as a stalled connection does
};

static Script Body(const std::string& text) {
  Script s;
  s.content_length = std::to_string(text.size());
  for (size_t at = 0; at < text.size(); at += 1000) s.chunks.push_back(text.substr(at, 1000));
  return s;
}

static Script Redirect(const std::string& to, int status = 302) {
  Script s;
  s.status = status;
  s.location = to;
  return s;
}

// A file served by byte ranges as GitHub's file host does: a 206 with Content-Range and an ETag.
struct Served {
  std::string bytes, etag = "\"0x8DECB24630B425D\"";
  bool ignore_range = false;  // a server that sends the whole file, a 200
  int status_instead = 0;     // not 0: this status, no body (an expired address's 403)
  size_t cut = 0;             // the body ends this many bytes short of what the headers say
};

class FakeTransport final : public DownloadTransport {
 public:
  std::map<std::string, Script> replies;  // by host and target; anything else is a 404
  std::map<std::string, Served> files;    // by host and target, ahead of replies
  std::vector<std::string> asked;
  std::vector<std::string> ranges;        // "<key> <first>-<last>", each range asked for
  std::function<void(size_t chunk)> on_chunk;
  std::function<void(FakeTransport&, const std::string& key, const ByteRange* range)> on_open;  // before each reply

  DownloadStatus Open(const HttpsAddress& to, const ByteRange* range, int, const std::atomic<bool>*, TransportReply& reply, std::string& why) override {
    const std::string key = to.host + to.target;
    asked.push_back(key);
    if (range) ranges.push_back(key + " " + std::to_string(range->first) + "-" + std::to_string(range->last));
    if (on_open) on_open(*this, key, range);
    now_ = nullptr;
    const auto file = files.find(key);
    if (file != files.end()) {
      const Served& f = file->second;
      current_ = Script{};
      reply.etag = f.etag;
      if (f.status_instead) {
        reply.status = f.status_instead;
      } else if (range && !f.ignore_range) {
        if (range->first > range->last || range->last >= f.bytes.size()) {
          reply.status = 416;
        } else {
          current_ = Body(f.bytes.substr(size_t(range->first), size_t(range->last - range->first + 1)));
          current_.status = 206;
          reply.content_range = "bytes " + std::to_string(range->first) + "-" + std::to_string(range->last) + "/" + std::to_string(f.bytes.size());
        }
      } else {
        current_ = Body(f.bytes);
      }
      if (f.cut && !current_.chunks.empty()) {
        std::string& last = current_.chunks.back();
        last.resize(last.size() - std::min(f.cut, last.size()));
      }
      if (reply.status == 0) reply.status = current_.status;
      reply.content_length = current_.content_length;
      now_ = &current_;
      next_ = 0;
      return DownloadStatus::kOk;
    }
    const auto it = replies.find(key);
    if (it == replies.end()) {
      reply.status = 404;
      return DownloadStatus::kOk;
    }
    if (it->second.open != DownloadStatus::kOk) {
      why = "a scripted failure";
      return it->second.open;
    }
    now_ = &it->second;
    next_ = 0;
    reply.status = now_->status;
    reply.location = now_->location;
    reply.content_length = now_->content_length;
    return DownloadStatus::kOk;
  }
  DownloadStatus Read(void* buffer, size_t capacity, size_t& got, int, const std::atomic<bool>* cancel, std::string& why) override {
    got = 0;
    if (next_ < now_->chunks.size()) {
      const std::string& chunk = now_->chunks[next_];
      got = std::min(capacity, chunk.size());
      std::memcpy(buffer, chunk.data(), got);
      if (on_chunk) on_chunk(next_);
      ++next_;
      return DownloadStatus::kOk;
    }
    if (now_->stall) {
      while (!cancel || !cancel->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      why = "cancelled";
      return DownloadStatus::kCancelled;
    }
    if (now_->after != DownloadStatus::kOk) why = "a scripted failure";
    return now_->after;
  }
  void Close() override { now_ = nullptr; }
  bool Asked(const std::string& key) const { return std::find(asked.begin(), asked.end(), key) != asked.end(); }

 private:
  const Script* now_ = nullptr;
  Script current_;
  size_t next_ = 0;
};

// ---- Download from NVIDIA (fm4setup/dlss_import.h): the pins against the SDK, the download on the scripted
// transport, the importer's end state, every failure leaving the folder as it was ----

static std::string HexOf(const Sha256Digest& d) {
  static const char* kHex = "0123456789abcdef";
  std::string s;
  for (uint8_t b : d) {
    s += kHex[b >> 4];
    s += kHex[b & 15];
  }
  return s;
}
static std::string Sha256Text(const std::string& bytes) {
  Sha256 h;
  h.Update(bytes.data(), bytes.size());
  return HexOf(h.Final());
}
static std::string ReadBytes(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
// The quoted text after "key" and its colon in a JSON file's text, as written; empty when absent.
static std::string JsonStringAfter(const std::string& text, const std::string& key) {
  const size_t k = text.find(key);
  if (k == std::string::npos) return {};
  const size_t colon = text.find(':', k + key.size());
  const size_t open = colon == std::string::npos ? colon : text.find('"', colon);
  const size_t close = open == std::string::npos ? open : text.find('"', open + 1);
  return close == std::string::npos ? std::string() : text.substr(open + 1, close - open - 1);
}
// host + target: FakeTransport's key for an address.
static std::string NvidiaKey(const std::string& url) {
  HttpsAddress a;
  ParseHttpsAddress(url, a);
  return a.host + a.target;
}
// Nothing of a download left in the DLSS folder: no working folder, and the folder itself only if it was there.
static bool DownloadLeftNothing(const fs::path& folder, bool folder_was_there) {
  std::error_code ec;
  return !fs::exists(folder / kNvidiaDownloadFolder, ec) && fs::exists(folder, ec) == folder_was_there;
}

void NvidiaTests(const fs::path& repo, const fs::path& scratch) {
  std::error_code ec;
  // The pins follow the SDKs the build fetches (bootstrap\toolchain.json, toolchain.lock.json).
  const std::string chain = ReadBytes(repo / "bootstrap" / "toolchain.json");
  const std::string lock = ReadBytes(repo / "bootstrap" / "toolchain.lock.json");
  if (!chain.empty() && !lock.empty()) {
    const std::string dlss_version = JsonStringAfter(chain, "\"name\": \"dlss\", \"version\"");
    const std::string sl_version = JsonStringAfter(chain, "\"name\": \"streamline\", \"version\"");
    Check(dlss_version == kNvidiaDlssVersion && sl_version == kNvidiaStreamlineVersion,
          "nvidia pins: the SDK versions are toolchain.json's (dlss " + dlss_version + ", streamline " + sl_version + ")");
    const std::string tag = std::string("/v") + kNvidiaDlssVersion + "/";
    Check(std::string(kNvidiaDlssWindows.url).find(tag) != std::string::npos &&
              std::string(kNvidiaDlssLinux.url).find(tag) != std::string::npos &&
              std::string(kNvidiaDlssLicence).find(tag) != std::string::npos &&
              std::string(kNvidiaDlssLinux.name) == std::string(kDlssLinuxPrefix) + kNvidiaDlssVersion,
          "nvidia pins: the DLSS addresses and the Linux file's name carry the SDK's version");
    Check(LowerAscii(JsonStringAfter(lock, "\"lib/Windows_x86_64/rel/nvngx_dlss.dll\"")) == kNvidiaDlssWindows.sha256 &&
              LowerAscii(JsonStringAfter(lock, std::string("\"lib/Linux_x86_64/rel/") + kNvidiaDlssLinux.name + "\"")) ==
                  kNvidiaDlssLinux.sha256,
          "nvidia pins: the DLSS files' hashes are toolchain.lock.json's");
    const std::string sl_tag = std::string("/v") + kNvidiaStreamlineVersion + "/";
    Check(std::string(kNvidiaStreamlineZip.url).find(sl_tag) != std::string::npos &&
              std::string(kNvidiaDlssgLicence).find(sl_tag) != std::string::npos &&
              std::string(kNvidiaStreamlineVersion).rfind(std::string(kDlssgPluginVersion) + ".", 0) == 0 &&
              std::string(kNvidiaDlssgPlugin.url) == kNvidiaStreamlineZip.url &&
              std::string(kNvidiaDlssgModel.url) == kNvidiaStreamlineZip.url,
          "nvidia pins: Streamline's zip and licence carry its version, the plugin's major.minor is kDlssgPluginVersion");
  } else {
    std::printf("skip  nvidia pins: no bootstrap\\toolchain.json / toolchain.lock.json under %s\n", PathToUtf8(repo).c_str());
  }
  for (const auto& [pin, what] : {std::pair{&kNvidiaDlssWindows, "dlss"}, std::pair{&kNvidiaDlssLinux, "dlss linux"},
                                  std::pair{&kNvidiaDlssgPlugin, "plugin"}, std::pair{&kNvidiaDlssgModel, "model"}}) {
    Check(DownloadTargetProblem(pin->url).empty() && std::string(pin->sha256).size() == 64 && pin->size > 0,
          std::string("nvidia pins: ") + what + "'s address is one the download may fetch, its hash a SHA-256");
  }
  Check(NvidiaDownloadOffered("", "310.9.1") && NvidiaDownloadOffered("3.7.20", "310.9.1") &&
            NvidiaDownloadOffered("310.5.0", "310.9.1") && !NvidiaDownloadOffered("310.9.1", "310.9.1") &&
            !NvidiaDownloadOffered("310.9.16", "310.9.1") && !NvidiaDownloadOffered("311.0.0", "310.9.1"),
        "nvidia download: offered when nothing usable is there or an older version, not for the same or newer");

  const fs::path base = scratch / "nvidia";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  const NvidiaFilePin* here = NvidiaDlssPinHere();
  // Linux's download on every system: NVIDIA's library when Tools\dlss has it, and a made-up one under a made-up
  // pin (the tests on a Linux PC have no Tools\dlss).
  {
    const fs::path library = repo / "Tools" / "dlss" / "lib" / "Linux_x86_64" / "rel" / kNvidiaDlssLinux.name;
    std::string made_up(4096, 'x');
    const unsigned char elf[20] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 62, 0};
    made_up.replace(0, sizeof(elf), reinterpret_cast<const char*>(elf), sizeof(elf));
    const std::string made_up_hash = Sha256Text(made_up);
    NvidiaFilePin made_up_pin = kNvidiaDlssLinux;
    made_up_pin.size = made_up.size();
    made_up_pin.sha256 = made_up_hash.c_str();
    for (const bool real : {false, true}) {
      if (real && !fs::exists(library, ec)) {
        std::printf("skip  nvidia download, linux: no NVIDIA library at %s\n", PathToUtf8(library).c_str());
        continue;
      }
      const NvidiaFilePin& pin = real ? kNvidiaDlssLinux : made_up_pin;
      const fs::path into = base / (real ? "linux-real" : "linux") / "dlss";
      FakeTransport fake;
      fake.files[NvidiaKey(pin.url)].bytes = real ? ReadBytes(library) : made_up;
      NvidiaDownloadOptions o;
      o.transport = &fake;
      o.system = DlssSystem::kLinux;
      if (!real) o.dlss_pin = &pin;
      const NvidiaDownloadResult r = DownloadNvidiaDlss(into, o);
      const fs::path added = DlssLinuxLibrary(into);
      Check(r.outcome == NvidiaDownloadOutcome::kAdded && r.message.empty() && added.filename() == pin.name &&
                Sha256File(added) == pin.sha256 && DownloadLeftNothing(into, true),
            std::string("nvidia download, linux: ") + (real ? "NVIDIA's library" : "a made-up library") +
                " added under the name the game looks for: " + NvidiaDownloadOutcomeName(r.outcome) + " " + r.message);
    }
  }
  // The SDK's own file (Tools\dlss, bootstrap's fetch from the same address), served as NVIDIA's GitHub would.
#ifdef _WIN32
  const fs::path sdk = repo / "Tools" / "dlss" / "lib" / "Windows_x86_64" / "rel" / "nvngx_dlss.dll";
#else
  const fs::path sdk = repo / "Tools" / "dlss" / "lib" / "Linux_x86_64" / "rel" / kNvidiaDlssLinux.name;
#endif
  if (here && fs::exists(sdk, ec)) {
    const std::string bytes = ReadBytes(sdk);
    const fs::path folder = base / "data" / "dlss";
    {
      FakeTransport fake;
      fake.files[NvidiaKey(here->url)].bytes = bytes;
      NvidiaDownloadOptions o;
      o.transport = &fake;
      uint64_t last = 0, total = 0;
      o.progress = [&](uint64_t d, uint64_t t) {
        last = d;
        total = t;
      };
      const NvidiaDownloadResult r = DownloadNvidiaDlss(folder, o);
      const fs::path added = InstalledDlssFile(folder);
      Check(r.outcome == NvidiaDownloadOutcome::kAdded && r.message.empty() && !added.empty() &&
                Sha256File(added) == here->sha256 && last == here->size && total == here->size &&
                DownloadLeftNothing(folder, true) && fake.asked.size() == 1,
            std::string("nvidia download: the pinned file added, its hash the pin's, nothing else left: ") +
                NvidiaDownloadOutcomeName(r.outcome) + " " + r.detail);
      // The same end state as importing the same file by hand.
      const fs::path by_hand = base / "by-hand" / "dlss";
      std::string error;
      const bool imported = ImportDlssFile(sdk, by_hand, &error);
      std::vector<std::string> a, b;
      for (const auto& e : fs::directory_iterator(folder, ec)) a.push_back(PathToUtf8(e.path().filename()));
      for (const auto& e : fs::directory_iterator(by_hand, ec)) b.push_back(PathToUtf8(e.path().filename()));
      std::sort(a.begin(), a.end());
      std::sort(b.begin(), b.end());
      const DlssFileCheck ca = CheckDlssFile(added), cb = CheckDlssFile(InstalledDlssFile(by_hand));
      Check(imported && a == b && Sha256File(added) == Sha256File(InstalledDlssFile(by_hand)) && ca.verdict == cb.verdict &&
                ca.usable() && ca.version == cb.version && ca.version == kNvidiaDlssVersion,
            "nvidia download: the folder ends as importing the same file by hand leaves it (" + ca.label + " " + ca.version + ")");
    }
    const std::string before = Sha256File(InstalledDlssFile(folder));
    const auto unchanged = [&] { return Sha256File(InstalledDlssFile(folder)) == before && DownloadLeftNothing(folder, true); };
    {
      // A wrong pinned hash: refused before the importer sees it; the file already there stays.
      FakeTransport fake;
      fake.files[NvidiaKey(here->url)].bytes = bytes;
      NvidiaFilePin wrong = *here;
      wrong.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
      NvidiaDownloadOptions o;
      o.transport = &fake;
      o.dlss_pin = &wrong;
      const NvidiaDownloadResult r = DownloadNvidiaDlss(folder, o);
      Check(r.outcome == NvidiaDownloadOutcome::kWrongFile && !r.message.empty() && unchanged(),
            "nvidia download: a wrong pinned hash refused, the folder as it was: " + r.message);
      const fs::path empty = base / "fresh" / "dlss";
      const NvidiaDownloadResult r2 = DownloadNvidiaDlss(empty, o);
      Check(r2.outcome == NvidiaDownloadOutcome::kWrongFile && DownloadLeftNothing(empty, false),
            "nvidia download: refused into a folder that wasn't there, the folder not left behind");
    }
    {
      // No network: the name lookup fails.
      FakeTransport fake;
      Script offline;
      offline.open = DownloadStatus::kOffline;
      fake.replies[NvidiaKey(here->url)] = offline;
      NvidiaDownloadOptions o;
      o.transport = &fake;
      const NvidiaDownloadResult r = DownloadNvidiaDlss(folder, o);
      Check(r.outcome == NvidiaDownloadOutcome::kOffline && r.message.find("couldn't reach NVIDIA's GitHub") != std::string::npos &&
                unchanged(),
            "nvidia download: offline, said plainly, the folder as it was: " + r.message);
    }
    {
      // Cut short, and cancelled part-way.
      FakeTransport fake;
      fake.files[NvidiaKey(here->url)].bytes = bytes;
      fake.files[NvidiaKey(here->url)].cut = 5000;
      NvidiaDownloadOptions o;
      o.transport = &fake;
      const NvidiaDownloadResult r = DownloadNvidiaDlss(folder, o);
      Check(r.outcome == NvidiaDownloadOutcome::kFailed && !r.message.empty() && unchanged(),
            std::string("nvidia download: a transfer cut short, the folder as it was: ") + NvidiaDownloadOutcomeName(r.outcome));
      FakeTransport fake2;
      fake2.files[NvidiaKey(here->url)].bytes = bytes;
      std::atomic<bool> cancel{false};
      fake2.on_chunk = [&](size_t chunk) {
        if (chunk == 20000) cancel = true;
      };
      o.transport = &fake2;
      o.cancel = &cancel;
      const NvidiaDownloadResult c = DownloadNvidiaDlss(folder, o);
      Check(c.outcome == NvidiaDownloadOutcome::kCancelled && c.message.empty() && unchanged(),
            std::string("nvidia download: cancelled part-way, no message, the folder as it was: ") + NvidiaDownloadOutcomeName(c.outcome));
    }
#ifdef _WIN32
    {
      // A corrupted file whose hash were pinned anyway: NVIDIA's signature refuses it (the importer's check).
      std::string bad = bytes;
      bad[bad.size() / 2] = char(bad[bad.size() / 2] ^ 0x5A);
      const std::string bad_hash = Sha256Text(bad);
      FakeTransport fake;
      fake.files[NvidiaKey(here->url)].bytes = bad;
      NvidiaFilePin pin = *here;
      pin.sha256 = bad_hash.c_str();
      NvidiaDownloadOptions o;
      o.transport = &fake;
      o.dlss_pin = &pin;
      const NvidiaDownloadResult r = DownloadNvidiaDlss(folder, o);
      Check(r.outcome == NvidiaDownloadOutcome::kNotSigned && r.message.find("isn't signed by NVIDIA") != std::string::npos &&
                unchanged(),
            "nvidia download: a changed file refused by NVIDIA's signature, the folder as it was: " + r.message);
      // The same file changed after it arrived: its hash refuses it first.
      FakeTransport fake2;
      fake2.files[NvidiaKey(here->url)].bytes = bytes;
      NvidiaDownloadOptions o2;
      o2.transport = &fake2;
      o2.tamper = [](const fs::path& f) { std::ofstream(f, std::ios::binary | std::ios::app) << "x"; };
      const NvidiaDownloadResult r2 = DownloadNvidiaDlss(folder, o2);
      Check(r2.outcome == NvidiaDownloadOutcome::kWrongFile && unchanged(), "nvidia download: a file changed after it arrived refused by its hash");
    }
#endif
  } else {
    std::printf("skip  nvidia download: no SDK file at %s\n", PathToUtf8(sdk).c_str());
  }

  // Frame generation: two entries of a Streamline zip, by ranges or the whole zip. NVIDIA's own pair when this PC has
  // one (FM4_TEST_DLSSG_DIR, the bin\x64 folder of the pinned Streamline download), else made-up files under made-up
  // pins (they pass the hashes and fail the importer's checks).
  std::string plugin_bytes, model_bytes;
  bool real = false;
  if (const char* given = std::getenv("FM4_TEST_DLSSG_DIR"); given && *given) {
    plugin_bytes = ReadBytes(PathFromUtf8(given) / kDlssgPluginName);
    model_bytes = ReadBytes(PathFromUtf8(given) / kDlssgModelName);
    real = Sha256Text(plugin_bytes) == kNvidiaDlssgPlugin.sha256 && Sha256Text(model_bytes) == kNvidiaDlssgModel.sha256;
  }
  if (!real) {
    plugin_bytes = std::string(70000, 'p') + "a made-up plugin";
    model_bytes = std::string(90000, 'm') + "a made-up model";
  }
  const fs::path zip_path = base / "streamline.zip";
  {
    std::vector<ZipIn> items;
    items.push_back({"README.md", std::vector<uint8_t>(5000, 'r')});
    items.push_back({"bin/x64/development/sl.dlss_g.dll", std::vector<uint8_t>(40000, 'd')});
    items.push_back({"bin/x64/nvngx_dlssg.dll", std::vector<uint8_t>(model_bytes.begin(), model_bytes.end())});
    items.push_back({"bin/x64/sl.dlss.dll", std::vector<uint8_t>(30000, 's')});
    items.push_back({"bin/x64/sl.dlss_g.dll", std::vector<uint8_t>(plugin_bytes.begin(), plugin_bytes.end())});
    items.push_back({"include/sl.h", std::vector<uint8_t>(8000, 'h')});
    WriteZip(zip_path, items, false);
  }
  const std::string zip_bytes = ReadBytes(zip_path);
  const std::string zip_hash = Sha256Text(zip_bytes), plugin_hash = Sha256Text(plugin_bytes), model_hash = Sha256Text(model_bytes);
  const std::string zip_url = "https://github.com/test/streamline/releases/download/v1/streamline.zip";
  const NvidiaZipPin zip_pin = {zip_url.c_str(), uint64_t(zip_bytes.size()), zip_hash.c_str()};
  const NvidiaFilePin plugin_pin = {kDlssgPluginName, zip_url.c_str(), "bin/x64/sl.dlss_g.dll", plugin_bytes.size(), plugin_hash.c_str()};
  const NvidiaFilePin model_pin = {kDlssgModelName, zip_url.c_str(), "bin/x64/nvngx_dlssg.dll", model_bytes.size(), model_hash.c_str()};
  const auto options = [&](FakeTransport& fake) {
    NvidiaDownloadOptions o;
    o.transport = &fake;
    o.zip_pin = &zip_pin;
    o.plugin_pin = &plugin_pin;
    o.model_pin = &model_pin;
    return o;
  };
  const fs::path fg = base / "fg" / "dlss";
  fs::create_directories(fg, ec);
  std::ofstream(fg / "keep.txt") << "the player's\n";
  const auto fg_clean = [&] {
    return DownloadLeftNothing(fg, true) && !fs::exists(fg / kDlssgPluginName, ec) && !fs::exists(fg / kDlssgModelName, ec) &&
           fs::exists(fg / "keep.txt", ec);
  };
  for (const bool whole : {false, true}) {
    FakeTransport fake;
    fake.files[NvidiaKey(zip_url)].bytes = zip_bytes;
    fake.files[NvidiaKey(zip_url)].ignore_range = whole;  // a server that won't send ranges: the whole zip instead
    const NvidiaDownloadResult r = DownloadNvidiaDlssg(fg, options(fake));
    const std::string how = whole ? "the whole zip (no ranges)" : "by ranges";
#ifdef _WIN32
    if (real) {
      const DlssgFilesCheck c = CheckDlssgFiles(fg / kDlssgPluginName);
      Check(r.outcome == NvidiaDownloadOutcome::kAdded && c.usable() && Sha256File(fg / kDlssgPluginName) == plugin_hash &&
                Sha256File(fg / kDlssgModelName) == model_hash && DownloadLeftNothing(fg, true) &&
                (whole ? r.detail.find("whole zip ok") != std::string::npos
                       : r.detail.find("; ranges, ") != std::string::npos && !fake.ranges.empty()),
            "nvidia download: frame generation's pair added " + how + ", " + std::to_string(r.bytes) + " of " +
                std::to_string(zip_bytes.size()) + " bytes: " + NvidiaDownloadOutcomeName(r.outcome) + " " + r.detail);
      std::string error;
      RemoveDlssgFiles(fg, &error);
      continue;
    }
#endif
    Check(r.outcome == NvidiaDownloadOutcome::kWrongFile && !r.message.empty() && fg_clean() &&
              r.detail.find(whole ? "whole zip ok" : "ranges,") != std::string::npos,
          "nvidia download: frame generation " + how + ", made-up files past their hashes refused by the importer's checks: " +
              NvidiaDownloadOutcomeName(r.outcome) + " (" + r.detail + ")");
  }
  {
    FakeTransport fake;
    fake.files[NvidiaKey(zip_url)].bytes = zip_bytes;
    NvidiaFilePin wrong = plugin_pin;
    wrong.sha256 = "1111111111111111111111111111111111111111111111111111111111111111";
    NvidiaDownloadOptions o = options(fake);
    o.plugin_pin = &wrong;
    const NvidiaDownloadResult r = DownloadNvidiaDlssg(fg, o);
    Check(r.outcome == NvidiaDownloadOutcome::kWrongFile && fg_clean() && r.detail.find("pinned 1111") != std::string::npos,
          "nvidia download: frame generation with a wrong pinned hash refused, the folder as it was");
    FakeTransport whole;
    whole.files[NvidiaKey(zip_url)].bytes = zip_bytes;
    whole.files[NvidiaKey(zip_url)].ignore_range = true;
    NvidiaZipPin wrong_zip = zip_pin;
    wrong_zip.sha256 = "2222222222222222222222222222222222222222222222222222222222222222";
    NvidiaDownloadOptions o2 = options(whole);
    o2.zip_pin = &wrong_zip;
    const NvidiaDownloadResult r2 = DownloadNvidiaDlssg(fg, o2);
    Check(r2.outcome == NvidiaDownloadOutcome::kWrongFile && fg_clean(), "nvidia download: the whole zip with a wrong pinned hash refused");
    FakeTransport off;
    Script offline;
    offline.open = DownloadStatus::kOffline;
    off.replies[NvidiaKey(zip_url)] = offline;
    const NvidiaDownloadResult r3 = DownloadNvidiaDlssg(fg, options(off));
    Check(r3.outcome == NvidiaDownloadOutcome::kOffline && fg_clean(), "nvidia download: frame generation offline, the folder as it was");
    // A zip whose entry was corrupted on the way: its CRC refuses it.
    std::string damaged = zip_bytes;
    {
      std::vector<ZipEntry> entries;
      std::string why;
      ReadZipDirectory(zip_path, entries, &why);
      for (const ZipEntry& e : entries) {
        if (e.name == "bin/x64/sl.dlss_g.dll") damaged[size_t(e.local_offset) + 30 + e.name.size() + 10] ^= 0x5A;
      }
      FakeTransport bad;
      bad.files[NvidiaKey(zip_url)].bytes = damaged;
      const NvidiaDownloadResult r4 = DownloadNvidiaDlssg(fg, options(bad));
      Check(r4.outcome == NvidiaDownloadOutcome::kWrongFile && fg_clean(),
            std::string("nvidia download: a damaged entry refused (CRC or hash), the folder as it was: ") + r4.detail);
    }
  }
  fs::remove_all(base, ec);
}

static void AddressTests() {
  for (const char* bad : {"http://github.com/x", "HTTP://github.com/x", "ftp://github.com/x", "//github.com/x", "/x", "x", "", "https://", "https:///x", "https:/github.com/x",
                          "https://evil-githubusercontent.com/x", "https://githubusercontent.com.evil.com/x", "https://github.com.evil.com/x", "https://notgithub.com/x",
                          "https://githubusercontent.com/x", "https://.githubusercontent.com/x", "https://a..githubusercontent.com/x", "https://-a.githubusercontent.com/x",
                          "https://github.com@evil.com/x", "https://user:pw@github.com/x", "https://github.com:443@evil.com/x", "https://github.com:8443/x", "https://github.com:80/x",
                          "https://github.com:/x", "https://github.com:0443/x", "https://github.com:443:443/x", "https://github.com:99999/x", "https://github.com./x",
                          "https://objects.githubusercontent.com./x", "https://github.com\\@evil.com/x", "https://evil.com\\.github.com/x", "https://github.com\\x", "https://github.com/x\\y",
                          "https://github%2ecom/x", "https://%67ithub.com/x", "https://objects.githubusercontent%2ecom/x", "https://g\xC4\xB1thub.com/x", "https://github.com\xE3\x80\x82/x",
                          "https://\xEF\xBD\x87ithub.com/x", "https://evil.com/github.com", "https://evil.com#.githubusercontent.com", "https://evil.com?.githubusercontent.com",
                          "https://[::1]/x", "https://127.0.0.1/x", "https://git hub.com/x", "https://github.com\t/x", "https://github.com/x\r\nEvil: 1", "https://git_hub.com/x"}) {
    Check(!DownloadTargetProblem(bad).empty(), std::string("download address refused: ") + bad);
  }
  Check(!DownloadTargetProblem("https://github.com/" + std::string(9000, 'a')).empty(), "download address refused: too long");
  for (const char* good : {"https://github.com/x", "https://GitHub.COM/x", "HTTPS://github.com/x", "https://github.com:443/x", "https://github.com", "https://github.com?a=1",
                           "https://objects.githubusercontent.com/x?sig=a%2Bb&e=1", "https://RELEASE-ASSETS.githubusercontent.com/a/b", "https://a.b.githubusercontent.com/"}) {
    Check(DownloadTargetProblem(good).empty(), std::string("download address allowed: ") + good + " " + DownloadTargetProblem(good));
  }
  HttpsAddress a;
  Check(ParseHttpsAddress("HTTPS://Objects.GitHubUserContent.com:443/a%2Fb?c=d#e", a).empty() && a.host == "objects.githubusercontent.com" && a.port == 443 && a.target == "/a%2Fb?c=d",
        "download address: lower-case host, the path and query kept as they are, no fragment");
  Check(ParseHttpsAddress("https://127.0.0.1:8443", a).empty() && a.host == "127.0.0.1" && a.port == 8443 && a.target == "/", "download address: a port, no path");
  Check(ParseHttpsAddress("https://github.com?x=1", a).empty() && a.target == "/?x=1", "download address: a query with no path");
  Check(IsDownloadHostAllowed("GITHUB.COM") && IsDownloadHostAllowed("objects.GitHubUserContent.com") && !IsDownloadHostAllowed("api.github.com") && !IsDownloadHostAllowed("github.com.") &&
            !IsDownloadHostAllowed("xgithub.com") && !IsDownloadHostAllowed("") && !IsDownloadHostAllowed("githubusercontent.com"),
        "download hosts: case-insensitive, on a dot boundary, nothing else of github.com");

  Check(ReleaseAssetPrefix(kRepo) == kDownloads, "asset address: the prefix comes from the repository");
  for (const char* bad : {"github.com", "github.com/a", "github.com/a/b/c", "/a/b", "github.com//b", "github.com/a/", "evil host/a/b", "github.com/../b", "github.com/a%2fb/c"}) {
    Check(ReleaseAssetPrefix(bad).empty(), std::string("asset address: not a repository: ") + bad);
  }
  const std::string d = kDownloads;
  const std::string good = d + "v0.5.0/FM4ever-0.5.0.zip";
  Check(AssetAddressProblem(good, kRepo).empty(), "asset address: a good one");
  Check(AssetAddressProblem(good, kRepo, "FM4ever-0.5.0.zip").empty(), "asset address: a good one, by name");
  Check(!AssetAddressProblem(good, kRepo, "release.json").empty(), "asset address: another file's name");
  Check(!AssetAddressProblem(good, "github.invalid/fm4ever/placeholder").empty(), "asset address: another repository's");
  Check(!AssetAddressProblem("https://github.invalid/fm4ever/placeholder/releases/download/v1/x", "github.invalid/fm4ever/placeholder").empty(),
        "asset address: the placeholder repository's host isn't on the list, so nothing can be fetched until the real one is set");
  Check(!AssetAddressProblem(good, "nonsense").empty(), "asset address: a repository that isn't one");
  for (const std::string& bad : std::vector<std::string>
       {"http://github.com/fm4ever/fm4ever/releases/download/v1/x", "https://github.com:8443/fm4ever/fm4ever/releases/download/v1/x",
        "https://evil.com/fm4ever/fm4ever/releases/download/v1/x", "https://objects.githubusercontent.com/fm4ever/fm4ever/releases/download/v1/x",
        "https://github.com/other/fm4ever/releases/download/v1/x", "https://github.com/fm4ever/fm4ever-evil/releases/download/v1/x",
        "https://github.com/fm4ever/fm4ever/releases/tag/v1/x", d + "../../../../evil/repo/releases/download/v1/x", d + "v1/../../evil", d + "../x", d + "./x", d + "v1/..", d + "v1/.",
        d + "v1/x?y=1", d + "v1/x#y", d + "v1%2fx", d + "v1/%2e%2e", d + "v1/sub/x", d + "v1", d + "v1/", d, d + "/x"}) {
    Check(!AssetAddressProblem(bad, kRepo).empty(), "asset address refused: " + bad);
  }
}

// One download with the scripted transport; what's left behind is checked by the caller.
static DownloadResult Fetch(FakeTransport& fake, const fs::path& dest, const std::string& url, uint64_t cap = 1 << 20, const std::function<void(DownloadRequest&)>& tweak = {}) {
  DownloadRequest q;
  q.url = url;
  q.dest = dest;
  q.max_bytes = cap;
  q.transport = &fake;
  if (tweak) tweak(q);
  return HttpsDownload(q);
}

static bool NothingLeft(const fs::path& dest) {
  fs::path part = dest;
  part += ".part";
  std::error_code ec;
  return !fs::exists(dest, ec) && !fs::exists(part, ec);
}

static void TransferTests(const fs::path& base) {
  std::error_code ec;
  fs::create_directories(base, ec);
  const fs::path dest = base / "file.bin";
  const std::string text(3500, 'x');
  const std::string start = "https://github.com/a";
  using S = DownloadStatus;
  const auto expect_fail = [&](FakeTransport& fake, S want, const std::string& what, uint64_t cap = 1 << 20, const std::function<void(DownloadRequest&)>& tweak = {}) {
    const DownloadResult r = Fetch(fake, dest, start, cap, tweak);
    Check(r.status == want && !r.error.empty() && NothingLeft(dest), what + " (" + DownloadStatusName(r.status) + ": " + r.error + ")");
    return r;
  };

  {  // A good one, with Content-Length, and progress up to its size.
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    uint64_t seen = 0, seen_total = 0;
    const DownloadResult r = Fetch(fake, dest, start, 1 << 20, [&](DownloadRequest& q) {
      q.progress = [&](uint64_t done, uint64_t total) {
        seen = done;
        seen_total = total;
      };
    });
    fs::path part = dest;
    part += ".part";
    Check(r.status == S::kOk && r.bytes == text.size() && update_tests::GetFile(dest) == text && !fs::exists(part, ec) && seen == text.size() && seen_total == text.size(),
          "download: a good one, progress and all");
    fs::remove(dest, ec);
  }
  {  // Size unknown.
    FakeTransport fake;
    Script s = Body(text);
    s.content_length.clear();
    fake.replies["github.com/a"] = s;
    uint64_t seen = 0, seen_total = 99;
    const DownloadResult r = Fetch(fake, dest, start, 1 << 20, [&](DownloadRequest& q) {
      q.progress = [&](uint64_t done, uint64_t total) {
        seen = done;
        seen_total = total;
      };
    });
    Check(r.status == S::kOk && update_tests::GetFile(dest) == text && seen == text.size() && seen_total == 0, "download: size unknown works, progress says total 0");
    fs::remove(dest, ec);
  }
  {  // An empty file is a file.
    FakeTransport fake;
    fake.replies["github.com/a"] = Body("");
    const DownloadResult r = Fetch(fake, dest, start);
    Check(r.status == S::kOk && fs::exists(dest, ec) && fs::file_size(dest, ec) == 0, "download: an empty file");
    fs::remove(dest, ec);
  }
  // Redirects.
  for (const int code : {301, 302, 303, 307, 308}) {
    FakeTransport fake;
    fake.replies["github.com/a"] = Redirect("https://objects.githubusercontent.com/b?sig=1%2B", code);
    fake.replies["objects.githubusercontent.com/b?sig=1%2B"] = Body(text);
    const DownloadResult r = Fetch(fake, dest, start);
    Check(r.status == S::kOk && update_tests::GetFile(dest) == text && r.hosts == std::vector<std::string>{"github.com", "objects.githubusercontent.com"},
          "download: redirect " + std::to_string(code) + " followed, the address unchanged");
    fs::remove(dest, ec);
  }
  const auto chain = [](FakeTransport& fake, int redirects) {
    for (int i = 0; i < redirects; ++i) fake.replies["github.com/" + std::to_string(i)] = Redirect("https://github.com/" + std::to_string(i + 1));
  };
  {
    FakeTransport fake;
    chain(fake, 5);
    fake.replies["github.com/5"] = Body(text);
    const DownloadResult r = Fetch(fake, dest, "https://github.com/0");
    Check(r.status == S::kOk && fake.asked.size() == 6, "download: 5 redirects are fine");
    fs::remove(dest, ec);
  }
  {
    FakeTransport fake;
    chain(fake, 6);
    fake.replies["github.com/6"] = Body(text);
    const DownloadResult r = Fetch(fake, dest, "https://github.com/0");
    Check(r.status == S::kTooManyRedirects && fake.asked.size() == 6 && NothingLeft(dest), "download: a sixth redirect isn't followed");
  }
  for (const char* where : {"https://evil.example/x", "http://github.com/x", "https://evil-githubusercontent.com/x", "https://github.com@evil.example/x", "https://github.com:8443/x",
                            "/relative", "//evil.example/x", "https://github.com./x", "https://github%2ecom/x"}) {
    FakeTransport fake;
    fake.replies["github.com/a"] = Redirect(where);
    expect_fail(fake, S::kHostRefused, std::string("download: a redirect refused before it is followed: ") + where);
    Check(fake.asked.size() == 1, "download: ... and nothing more was asked");
  }
  {
    FakeTransport fake;
    fake.replies["github.com/a"] = Redirect("");
    expect_fail(fake, S::kHttpStatus, "download: a redirect with no address");
  }
  {  // The first address is held to the rules too, unless a test says otherwise; its redirects always are.
    FakeTransport fake;
    fake.replies["evil.example/a"] = Body(text);
    DownloadResult r = Fetch(fake, dest, "https://evil.example/a");
    Check(r.status == S::kHostRefused && fake.asked.empty() && NothingLeft(dest), "download: a first address off the list isn't asked");
    r = Fetch(fake, dest, "http://github.com/a");
    Check(r.status == S::kHostRefused && fake.asked.empty() && NothingLeft(dest), "download: a first address on http isn't asked");
    const auto any = [](DownloadRequest& q) { q.any_first_host = true; };
    r = Fetch(fake, dest, "https://evil.example/a", 1 << 20, any);
    Check(r.status == S::kOk, "download: a first address off the list, when a test says so");
    fs::remove(dest, ec);
    r = Fetch(fake, dest, "http://evil.example/a", 1 << 20, any);
    Check(r.status == S::kHostRefused, "download: http isn't possible even then");
    fake.replies["evil.example/b"] = Redirect("https://evil.example/a");
    r = Fetch(fake, dest, "https://evil.example/b", 1 << 20, any);
    Check(r.status == S::kHostRefused && NothingLeft(dest), "download: its redirect off the list is still refused");
  }
  // Statuses and failures before the body.
  for (const int code : {204, 206, 304, 403, 404, 500, 503}) {
    FakeTransport fake;
    Script s = Body(text);
    s.status = code;
    fake.replies["github.com/a"] = s;
    const DownloadResult r = expect_fail(fake, S::kHttpStatus, "download: HTTP " + std::to_string(code));
    Check(r.http_status == code, "download: ... the status is reported");
  }
  for (const S s : {S::kOffline, S::kNetwork, S::kCertificate, S::kCancelled}) {
    FakeTransport fake;
    fake.replies["github.com/a"].open = s;
    expect_fail(fake, s, std::string("download: the request fails: ") + DownloadStatusName(s));
  }
  // Sizes.
  {
    FakeTransport fake;
    Script s = Body(text);
    s.content_length = std::to_string(text.size() + 1);
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kTruncated, "download: Content-Length more than arrived (a dropped connection)");
  }
  {
    FakeTransport fake;
    Script s = Body(text);
    s.content_length = std::to_string(text.size() - 1);
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kTruncated, "download: Content-Length less than arrived");
  }
  for (const char* bad : {"abc", "12x", "-5", "+5", " 5", "99999999999999999999"}) {
    FakeTransport fake;
    Script s = Body(text);
    s.content_length = bad;
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kNetwork, std::string("download: Content-Length that isn't a number: ") + bad);
  }
  {
    FakeTransport fake;
    Script s = Body(text);
    s.after = S::kNetwork;
    s.content_length = std::to_string(text.size() * 2);
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kNetwork, "download: a connection reset part-way");
  }
  {
    FakeTransport fake;
    Script s = Body(text);
    s.content_length.clear();
    s.after = S::kNetwork;
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kNetwork, "download: a connection reset part-way, size unknown");
  }
  {  // Over the cap: by what the reply says, before a byte is read; by what arrives, as soon as it does.
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    bool read_any = false;
    fake.on_chunk = [&](size_t) { read_any = true; };
    expect_fail(fake, S::kTooLarge, "download: Content-Length over the cap", text.size() - 1);
    Check(!read_any, "download: ... stopped before the body");
    Script s = Body(text);
    s.content_length.clear();
    fake.replies["github.com/a"] = s;
    size_t chunks = 0;
    fake.on_chunk = [&](size_t) { ++chunks; };
    expect_fail(fake, S::kTooLarge, "download: over the cap with no Content-Length", 1500);
    Check(chunks == 2, "download: ... stopped at the chunk that passed it");
    const DownloadResult exact = Fetch(fake, dest, start, text.size());
    Check(exact.status == S::kOk, "download: exactly at the cap is fine");
    fs::remove(dest, ec);
  }
  const auto exact_size = [](DownloadRequest& q) { q.exact_size = true; };
  {
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    expect_fail(fake, S::kTruncated, "download: an exact size, the reply says less", text.size() + 1, exact_size);
    expect_fail(fake, S::kTooLarge, "download: an exact size, the reply says more", text.size() - 1, exact_size);
    Script s = Body(text);
    s.content_length.clear();
    fake.replies["github.com/a"] = s;
    expect_fail(fake, S::kTruncated, "download: an exact size, fewer arrive", text.size() + 1, exact_size);
    expect_fail(fake, S::kTooLarge, "download: an exact size, more arrive", text.size() - 1, exact_size);
    const DownloadResult r = Fetch(fake, dest, start, text.size(), exact_size);
    Check(r.status == S::kOk, "download: an exact size, with none announced");
    fs::remove(dest, ec);
  }
  // Cancel.
  {
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    std::atomic<bool> cancel{false};
    fake.on_chunk = [&](size_t i) {
      if (i == 1) cancel = true;
    };
    size_t writes = 0;
    expect_fail(fake, S::kCancelled, "download: cancelled mid-stream", 1 << 20, [&](DownloadRequest& q) {
      q.cancel = &cancel;
      q.progress = [&](uint64_t, uint64_t) { ++writes; };
    });
    Check(writes == 2, "download: ... stops at once");
  }
  {
    FakeTransport fake;
    fake.replies["github.com/a"] = Redirect("https://github.com/b");
    fake.replies["github.com/b"] = Body(text);
    std::atomic<bool> cancel{true};
    expect_fail(fake, S::kCancelled, "download: cancelled before it began", 1 << 20, [&](DownloadRequest& q) { q.cancel = &cancel; });
    Check(fake.asked.empty(), "download: ... nothing was asked");
  }
  {  // A connection that has stopped: Read is blocked until the cancel comes from another thread.
    FakeTransport fake;
    Script s = Body(text);
    s.content_length.clear();
    s.stall = true;
    fake.replies["github.com/a"] = s;
    std::atomic<bool> cancel{false};
    std::thread later([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      cancel = true;
    });
    expect_fail(fake, S::kCancelled, "download: cancelled on a stalled connection", 1 << 20, [&](DownloadRequest& q) { q.cancel = &cancel; });
    later.join();
  }
  // The disk.
  for (const char* point : {"download-open", "download-write", "download-flush", "download-rename"}) {
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    expect_fail(fake, S::kDisk, std::string("download: the disk fails at ") + point, 1 << 20, [&](DownloadRequest& q) {
      q.fault = [point](std::string_view p, std::string_view) { return p == point; };
    });
  }
  {
    FakeTransport fake;
    fake.replies["github.com/a"] = Body(text);
    const DownloadResult r = Fetch(fake, base / "no such folder" / "file.bin", start);
    Check(r.status == S::kDisk, "download: a folder that isn't there");
  }
  {  // A file from before stays as it was on a failure, and is replaced by a good download.
    FakeTransport fake;
    update_tests::PutFile(dest, "from before");
    fake.replies["github.com/a"] = Redirect("https://evil.example/");
    Check(Fetch(fake, dest, start).status == S::kHostRefused && update_tests::GetFile(dest) == "from before", "download: a failure leaves a file from before alone");
    fake.replies["github.com/a"] = Body(text);
    Check(Fetch(fake, dest, start).status == S::kOk && update_tests::GetFile(dest) == text, "download: a good one replaces it");
    fs::remove(dest, ec);
  }
#ifdef _WIN32
  {  // The real transport, as far as it goes with no network: nothing is sent.
    DownloadRequest q;
    q.url = "http://example.invalid/";
    q.dest = dest;
    q.max_bytes = 100;
    q.any_first_host = true;
    Check(HttpsDownload(q).status == S::kHostRefused && NothingLeft(dest), "download: http:// refused by the real thing too");
  }
#else
  {
    DownloadRequest q;
    q.url = start;
    q.dest = dest;
    q.max_bytes = 100;
    Check(HttpsDownload(q).status == S::kNotAvailable && NothingLeft(dest), "download: not available on this system");
  }
#endif
}

static void AssetTests(const fs::path& repo) {
  const std::string page = "https://github.com/fm4ever/fm4ever/releases";
  const std::string d = kDownloads;
  const auto asset = [&](const std::string& name, const std::string& url, const std::string& size = "1234") {
    return "{\"id\":1,\"name\":\"" + name + "\",\"size\":" + size + ",\"browser_download_url\":\"" + url + "\",\"state\":\"uploaded\"}";
  };
  const auto one = [&](const std::string& name) { return asset(name, d + "v0.5.0/" + name); };
  const std::string zip = one("FM4ever-0.5.0.zip"), list = one("release.json"), sig = one("release.json.sig"), sums = one("SHA256SUMS");
  const auto reply = [&](const std::string& assets_json) {
    return "{\"tag_name\":\"v0.5.0\",\"html_url\":\"https://github.com/fm4ever/fm4ever/releases/tag/v0.5.0\",\"draft\":false,\"prerelease\":false,\"body\":\"text\"" + assets_json + "}";
  };
  const auto listed = [&](const std::vector<std::string>& items) {
    std::string t = ",\"assets\":[";
    for (size_t i = 0; i < items.size(); ++i) t += (i ? "," : "") + items[i];
    return reply(t + "]");
  };
  using K = UpdateCheckResult::Kind;

  LatestRelease rel;
  std::string why;
  Check(ParseLatestRelease(listed({zip, list}), &rel, &why) && rel.assets.size() == 2 && rel.assets[0].name == "FM4ever-0.5.0.zip" && rel.assets[0].size == 1234 &&
            rel.assets[1].url == d + "v0.5.0/release.json" && rel.assets_problem.empty(),
        "assets: read from the reply");

  UpdateCheckResult r = EvaluateLatestRelease(listed({zip, list, sig, sums}), "0.4.0", page, kRepo);
  Check(r.kind == K::kNewer && r.page == page + "/tag/v0.5.0" && r.can_update && r.assets.has_sums && r.assets.zip.url == d + "v0.5.0/FM4ever-0.5.0.zip" && r.assets.list.name == "release.json" &&
            r.assets.signature.name == "release.json.sig" && r.assets.version == "0.5.0" && r.assets.tag == "v0.5.0",
        "assets: all four found");
  r = EvaluateLatestRelease(listed({one("other.txt"), zip, list, sig}), "0.4.0", page, kRepo);
  Check(r.can_update && !r.assets.has_sums, "assets: SHA256SUMS is optional, other files don't matter");

  // Anything wrong: the notice and the page work as ever, and only the update in the app is off.
  const auto unavailable = [&](const std::string& json, const std::string& what) {
    const UpdateCheckResult u = EvaluateLatestRelease(json, "0.4.0", page, kRepo);
    Check(u.kind == K::kNewer && u.latest == "0.5.0" && u.page == page + "/tag/v0.5.0" && !u.can_update && !u.no_update_why.empty(),
          "assets: " + what + ": the notice stays, no update in the app (" + u.no_update_why + ")");
  };
  unavailable(reply(""), "no assets field");
  unavailable(reply(",\"assets\":null"), "assets null");
  unavailable(reply(",\"assets\":\"none\""), "assets a string");
  unavailable(reply(",\"assets\":{}"), "assets an object");
  unavailable(listed({}), "assets empty");
  unavailable(listed({list, sig}), "no zip");
  unavailable(listed({zip, sig}), "no list");
  unavailable(listed({zip, list}), "no signature");
  unavailable(listed({one("FM4ever-0.4.0.zip"), list, sig}), "another version's zip");
  unavailable(listed({"5", list, sig}), "an asset that isn't an object");
  unavailable(listed({"{\"name\":\"release.json\"}", zip, list, sig}), "an asset with no address or size");
  unavailable(listed({"{\"name\":5,\"size\":1,\"browser_download_url\":\"x\"}", zip, list, sig}), "a name that isn't a string");
  unavailable(listed({asset("x", "https://github.com/x", "\"12\""), zip, list, sig}), "a size that isn't a number");
  unavailable(listed({asset("x", "https://github.com/x", "-1"), zip, list, sig}), "a negative size");
  unavailable(listed({zip, zip, list, sig}), "the zip twice");
  unavailable(listed({asset("FM4ever-0.5.0.zip", "https://evil.example/fm4ever/fm4ever/releases/download/v0.5.0/FM4ever-0.5.0.zip"), list, sig}), "a zip on another host");
  unavailable(listed({asset("FM4ever-0.5.0.zip", "http://github.com/fm4ever/fm4ever/releases/download/v0.5.0/FM4ever-0.5.0.zip"), list, sig}), "a zip on http");
  unavailable(listed({asset("FM4ever-0.5.0.zip", "https://github.com/other/repo/releases/download/v0.5.0/FM4ever-0.5.0.zip"), list, sig}), "a zip of another repository");
  unavailable(listed({asset("FM4ever-0.5.0.zip", d + "v0.4.0/FM4ever-0.5.0.zip"), list, sig}), "a zip under another tag");
  unavailable(listed({asset("FM4ever-0.5.0.zip", d + "v0.5.0/evil.zip"), list, sig}), "a zip at another file's address");
  unavailable(listed({asset("FM4ever-0.5.0.zip", d + "v0.5.0/../../x/FM4ever-0.5.0.zip"), list, sig}), "dot-segments in an address");
  unavailable(listed({zip, list, sig, asset("SHA256SUMS", "https://evil.example/SHA256SUMS")}), "a bad address on the optional file");
  r = EvaluateLatestRelease(listed({zip, list, sig}), "0.5.0", page, kRepo);
  Check(r.kind == K::kUpToDate && !r.can_update, "assets: up to date: nothing to update");
  // The real call: the repository built in.
  r = EvaluateLatestRelease(listed({zip, list, sig}), "0.4.0", page);
  Check(r.kind == K::kNewer && !BuiltInReleasesRepo().empty() && (r.can_update == (BuiltInReleasesRepo() == kRepo)), "assets: the built-in repository decides (" + std::string(BuiltInReleasesRepo()) + ")");
  ReleaseAssets found;
  rel = LatestRelease{};
  ParseLatestRelease(listed({zip, list, sig}), &rel, &why);
  Check(!FindReleaseAssets(rel, "not a version", kRepo, found, &why) && !FindReleaseAssets(rel, "v0.5.0", kRepo, found, &why), "assets: asked for something that isn't a version");
  Check(FindReleaseAssets(rel, "0.5.0", kRepo, found, &why), "assets: asked for the version");
  // Only the CMake file says what the repository is.
  const std::string cmake = update_tests::GetFile(repo / "setup" / "CMakeLists.txt");
  {
    Check(cmake.find("set(FM4EVER_RELEASES_REPO \"" + std::string(BuiltInReleasesRepo()) + "\")") != std::string::npos, "assets: the repository built in is CMakeLists.txt's");
  }
}

// The release flow's parts.
struct Flow {
  fs::path dir;
  ReleaseDownloadInput in;
  FakeTransport fake;
  std::string zip_key;
};

static std::string KeyOf(const std::string& name) { return "github.com/fm4ever/fm4ever/releases/download/v0.5.0/" + name; }

// A fresh copy of the old install, and a transport that serves a good release through a redirect, as GitHub does.
static void Prepare(Flow& f, const fs::path& pristine, const fs::path& dir, const Made& m, const Key& k) {
  update_tests::FreshCopy(pristine, dir);
  f.dir = dir;
  f.in.install = dir;
  f.in.from = "0.4.0";
  f.in.to = "0.5.0";
  f.in.key = k.pub;
  f.in.repo = kRepo;
  f.in.transport = &f.fake;
  const auto asset = [](const std::string& name) { return ReleaseAsset{name, std::string(kDownloads) + "v0.5.0/" + name, 1}; };
  f.in.assets.version = "0.5.0";
  f.in.assets.tag = "v0.5.0";
  f.in.assets.zip = asset("FM4ever-0.5.0.zip");
  f.in.assets.list = asset("release.json");
  f.in.assets.signature = asset("release.json.sig");
  f.zip_key = KeyOf("FM4ever-0.5.0.zip");
  f.fake.replies[KeyOf("release.json")] = Redirect("https://objects.githubusercontent.com/list?sig=1");
  f.fake.replies["objects.githubusercontent.com/list?sig=1"] = Body(m.outer);
  f.fake.replies[KeyOf("release.json.sig")] = Body(m.outer_sig);
  f.fake.replies[f.zip_key] = Redirect("https://release-assets.githubusercontent.com/zip?sig=2");
  f.fake.replies["release-assets.githubusercontent.com/zip?sig=2"] = Body(update_tests::GetFile(m.zip));
}

static bool ZipAsked(const Flow& f) { return f.fake.Asked(f.zip_key) || f.fake.Asked("release-assets.githubusercontent.com/zip?sig=2"); }

// With the lock released: the install is the old one, file by file, and no working folder is left.
static bool AsItWas(const fs::path& dir, const fs::path& pristine, std::string* why) {
  std::error_code ec;
  if (fs::exists(dir / ".fm4update", ec)) {
    *why = ".fm4update is still there";
    return false;
  }
  return SameTree(dir, pristine, why);
}

// What is in .fm4update, but the lock.
static size_t Leftovers(const fs::path& dir) {
  std::error_code ec;
  size_t n = 0;
  for (fs::directory_iterator it(dir / ".fm4update", ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().filename() != "update.lock") ++n;
  }
  return n;
}

using Problem = ReleaseDownloadResult::Problem;

static void ReleaseFlowTests(const fs::path& base) {
  const Key k = update_tests::MakeKey(7), other = update_tests::MakeKey(8);
  const fs::path pristine = base / "pristine", dir = base / "install";
  update_tests::MakeOldInstall(pristine, k);
  const Made m = update_tests::MakeRelease(base / "release" / "FM4ever-0.5.0.zip", update_tests::NewSpec(), k);
  std::error_code ec;

  // Runs a release download that must fail with the install untouched and nothing left but the lock.
  const auto expect = [&](const std::function<void(Flow&, UpdateControl&)>& setup, Problem want, DownloadStatus transfer, bool zip_may_be_asked, const std::string& what) {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    UpdateControl c;
    setup(f, c);
    std::string w;
    ReleaseDownloadResult r;
    {
      UpdateLock lock;
      Check(lock.Acquire(dir, 0, &w), "release download: the lock");
      r = DownloadRelease(lock, f.in, c);
      Check(lock.held() && Leftovers(dir) == 0, what + ": nothing left but the lock");
    }
    Check(r.problem == want && r.transfer == transfer && !r.error.empty(), what + " (" + r.error + ")");
    if (!zip_may_be_asked) Check(!ZipAsked(f), what + ": the zip was never asked for");
    Check(AsItWas(dir, pristine, &w), what + ": the install is as it was " + w);
    return r;
  };
  using S = DownloadStatus;

  // The whole way: the journal says downloading, the zip passes CheckReleaseZip, the update goes through.
  {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    uint64_t seen = 0, seen_total = 0;
    UpdateControl c;
    c.progress = [&](uint64_t done, uint64_t total) {
      seen = done;
      seen_total = total;
    };
    f.in.setup_version = "0.4.0";
    std::string why;
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "release download: the lock");
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, c);
    const uint64_t zip_size = fs::file_size(m.zip, ec);
    Check(r.ok() && r.error.empty() && r.transfer == S::kOk, "release download: a good one " + r.error);
    Check(r.list.version == "0.5.0" && r.list.notes == std::vector<std::string>{"A note."} && r.list.game_code == "kit", "release download: the result has the verified list");
    Check(seen == zip_size && seen_total == zip_size, "release download: progress is the zip's");
    Check(r.hosts == std::vector<std::string>{"github.com", "objects.githubusercontent.com", "github.com", "github.com", "release-assets.githubusercontent.com"},
          "release download: the list first, then its signature, then the zip");
    UpdateJournal j;
    bool exists = false;
    Check(ReadUpdateJournal(dir, j, &exists, &why) && j.state == UpdateState::kDownloading && j.from == "0.4.0" && j.to == "0.5.0", "release download: the journal says downloading");
    Check(update_tests::GetFile(r.check.zip) == update_tests::GetFile(m.zip) && r.check.zip.parent_path() == dir / ".fm4update", "release download: the zip is in .fm4update, whole");
    fs::path part = r.check.zip;
    part += ".part";
    Check(!fs::exists(part, ec), "release download: no .part");
    ReleaseCheckInput in = r.check;
    in.setup_version = "0.4.0";
    CheckedRelease rel;
    Check(CheckReleaseZip(in, rel, &why), "release download: CheckReleaseZip passes on it " + why);
    UpdatePlan plan;
    Check(PlanUpdate(dir, rel, plan, UpdateControl{}, &why) && StageUpdate(lock, dir, rel, "0.4.0", plan, UpdateControl{}, &why), "release download: stage from it " + why);
    Check(SwapUpdate(lock, dir, UpdateControl{}).outcome == UpdateOutcome::kNeedsFinish && FinishUpdate(lock, dir, UpdateControl{}).outcome == UpdateOutcome::kNeedsGameCode &&
              CompleteUpdate(lock, dir, update_tests::KitOf(dir), UpdateControl{}, &why),
          "release download: the update goes through " + why);
    lock.Release();
    const fs::path new_tree = base / "new-tree";
    update_tests::MakeNewInstall(new_tree, pristine, update_tests::NewSpec(), k);
    std::string w;
    Check(!fs::exists(dir / ".fm4update", ec) && SameTree(dir, new_tree, &w), "release download: the new version, complete " + w);
    fs::remove_all(new_tree, ec);
  }

  // The list decides, before the zip is touched.
  const auto serve_list = [](Flow& f, const std::string& list, const std::string& sig) {
    f.fake.replies["objects.githubusercontent.com/list?sig=1"] = Body(list);
    f.fake.replies[KeyOf("release.json.sig")] = Body(sig);
  };
  expect([&](Flow& f, UpdateControl&) { serve_list(f, m.outer, update_tests::Sign(other, m.outer)); }, Problem::kListRefused, S::kOk, false, "release download: a list signed with another key");
  expect([&](Flow& f, UpdateControl&) { serve_list(f, m.outer + " ", m.outer_sig); }, Problem::kListRefused, S::kOk, false, "release download: a list changed after signing");
  expect([&](Flow& f, UpdateControl&) { serve_list(f, m.outer, "not a signature\n"); }, Problem::kListRefused, S::kOk, false, "release download: a signature file that isn't one");
  expect([&](Flow& f, UpdateControl&) { serve_list(f, "{}", update_tests::Sign(k, "{}")); }, Problem::kListRefused, S::kOk, false, "release download: a signed list that isn't a list");
  {
    update_tests::Spec s = update_tests::NewSpec();
    s.version = "0.6.0";
    const Made wrong = update_tests::MakeRelease(base / "release2" / "FM4ever-0.6.0.zip", s, k);
    expect([&](Flow& f, UpdateControl&) { serve_list(f, wrong.outer, wrong.outer_sig); }, Problem::kWrongVersion, S::kOk, false, "release download: a good list of another version");
    s.version = "0.5.0";
    s.min_setup = "0.5.0";
    const Made newer = update_tests::MakeRelease(base / "release3" / "FM4ever-0.5.0.zip", s, k);
    expect(
        [&](Flow& f, UpdateControl&) {
          serve_list(f, newer.outer, newer.outer_sig);
          f.in.setup_version = "0.4.0";
        },
        Problem::kSetupTooOld, S::kOk, false, "release download: a list this setup is too old for");
  }
  {  // A list inside a zip is signed as well, but can't stand in for the one beside it: it has no zip's size or hash.
    const std::string inner = update_tests::ListText(update_tests::NewSpec(), "", 0);
    expect([&](Flow& f, UpdateControl&) { serve_list(f, inner, update_tests::Sign(k, inner)); }, Problem::kListRefused, S::kOk, false, "release download: the list from inside a zip");
  }
  expect([&](Flow&, UpdateControl& c) { c.fault = [](std::string_view p, std::string_view) { return p == "space"; }; }, Problem::kNoSpace, S::kOk, false, "release download: not enough space");

  // The list's and the signature's own downloads.
  expect([&](Flow& f, UpdateControl&) { f.fake.replies.erase("objects.githubusercontent.com/list?sig=1"); }, Problem::kTransfer, S::kHttpStatus, false, "release download: the list's 404");
  expect([&](Flow& f, UpdateControl&) { f.fake.replies.erase(KeyOf("release.json.sig")); }, Problem::kTransfer, S::kHttpStatus, false, "release download: the signature's 404");
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[KeyOf("release.json.sig")] = Body(std::string(5000, 'a')); }, Problem::kTransfer, S::kTooLarge, false, "release download: a signature over its cap");
  {
    Script huge;
    huge.content_length = std::to_string(kMaxReleaseListBytes + 1);
    expect([&](Flow& f, UpdateControl&) { f.fake.replies["objects.githubusercontent.com/list?sig=1"] = huge; }, Problem::kTransfer, S::kTooLarge, false, "release download: a list over its cap");
  }
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[KeyOf("release.json")] = Redirect("https://evil.example/list"); }, Problem::kTransfer, S::kHostRefused, false, "release download: the list's redirect off the list");

  // The zip.
  const std::string zip_bytes = update_tests::GetFile(m.zip);
  const std::string zip_hop = "release-assets.githubusercontent.com/zip?sig=2";
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[zip_hop] = Body(zip_bytes + "x"); }, Problem::kTransfer, S::kTooLarge, true, "release download: a zip the reply says is larger than signed");
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[zip_hop] = Body(zip_bytes.substr(1)); }, Problem::kTransfer, S::kTruncated, true, "release download: a zip the reply says is shorter than signed");
  {
    Script longer = Body(zip_bytes + "x"), shorter = Body(zip_bytes.substr(1));
    longer.content_length.clear();
    shorter.content_length.clear();
    expect([&](Flow& f, UpdateControl&) { f.fake.replies[zip_hop] = longer; }, Problem::kTransfer, S::kTooLarge, true, "release download: a zip arriving larger than signed");
    expect([&](Flow& f, UpdateControl&) { f.fake.replies[zip_hop] = shorter; }, Problem::kTransfer, S::kTruncated, true, "release download: a zip arriving shorter than signed");
  }
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[f.zip_key] = Redirect("https://evil-githubusercontent.com/zip"); }, Problem::kTransfer, S::kHostRefused, true, "release download: the zip's redirect off the list");
  expect([&](Flow& f, UpdateControl&) { f.fake.replies[f.zip_key] = Redirect("http://objects.githubusercontent.com/zip"); }, Problem::kTransfer, S::kHostRefused, true, "release download: the zip's redirect to http");
  expect([&](Flow&, UpdateControl& c) { c.fault = [](std::string_view p, std::string_view path) { return p == "download-write" && path.find(".zip") != std::string_view::npos; }; },
         Problem::kTransfer, S::kDisk, true, "release download: the disk fills during the zip");
  expect([&](Flow&, UpdateControl& c) { c.fault = [](std::string_view p, std::string_view path) { return p == "download-write" && path == "release.json"; }; },
         Problem::kTransfer, S::kDisk, false, "release download: the disk fills during the list");

  // Cancelled: during each of the three, and before all of them.
  {
    std::atomic<bool> cancel{false};
    for (const char* name : {"release.json", "release.json.sig", "FM4ever-0.5.0.zip"}) {
      cancel = false;
      expect(
          [&](Flow& f, UpdateControl& c) {
            c.cancel = &cancel;
            c.fault = [&, name](std::string_view p, std::string_view path) {
              if (p == "download-write" && path == name) cancel = true;
              return false;
            };
          },
          Problem::kTransfer, S::kCancelled, std::string(name) == "FM4ever-0.5.0.zip", std::string("release download: cancelled during ") + name);
    }
    cancel = true;
    expect([&](Flow&, UpdateControl& c) { c.cancel = &cancel; }, Problem::kTransfer, S::kCancelled, false, "release download: cancelled before it began");
  }
  {  // Stalled and cancelled in the zip.
    std::atomic<bool> cancel{false};
    Script stalled = Body(zip_bytes.substr(0, 100));
    stalled.content_length = std::to_string(zip_bytes.size());
    stalled.stall = true;
    std::thread later;
    expect(
        [&](Flow& f, UpdateControl& c) {
          f.fake.replies[zip_hop] = stalled;
          c.cancel = &cancel;
          later = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            cancel = true;
          });
        },
        Problem::kTransfer, S::kCancelled, true, "release download: cancelled on a stalled zip");
    later.join();
  }

  // Addresses are looked at before anything is written: a bad one doesn't even make a journal.
  for (const std::string& bad : {std::string("https://evil.example/x"), std::string("http://github.com/fm4ever/fm4ever/releases/download/v0.5.0/FM4ever-0.5.0.zip"),
                                 std::string(kDownloads) + "v0.5.0/other.zip", std::string("https://github.com/other/repo/releases/download/v0.5.0/FM4ever-0.5.0.zip")}) {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    f.in.assets.zip.url = bad;
    std::string w;
    UpdateLock lock;
    lock.Acquire(dir, 0, &w);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    bool exists = true;
    UpdateJournal j;
    ReadUpdateJournal(dir, j, &exists, nullptr);
    Check(r.problem == Problem::kTransfer && r.transfer == S::kHostRefused && f.fake.asked.empty() && !exists, "release download: an asset address refused before anything: " + bad);
  }
  {  // The built-in repository is the default, and it's what a real input holds: with today's placeholder nothing can go.
    Flow f;
    Prepare(f, pristine, dir, m, k);
    f.in.repo = std::string(BuiltInReleasesRepo());
    std::string w;
    UpdateLock lock;
    lock.Acquire(dir, 0, &w);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(BuiltInReleasesRepo() == kRepo || (r.transfer == S::kHostRefused && f.fake.asked.empty()), "release download: another repository's addresses, with the one built in");
    Check(ReleaseDownloadInput{}.repo == BuiltInReleasesRepo(), "release download: the input's default is the built-in repository");
  }
  {  // No lock: nothing happens.
    Flow f;
    Prepare(f, pristine, dir, m, k);
    UpdateLock lock;
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    std::string w;
    Check(r.problem == Problem::kCouldNotStart && f.fake.asked.empty() && AsItWas(dir, pristine, &w), "release download: refused without the lock " + w);
  }
  {  // An earlier update's journal isn't touched: its way back may be what the player needs.
    Flow f;
    Prepare(f, pristine, dir, m, k);
    std::string w;
    UpdateLock lock;
    lock.Acquire(dir, 0, &w);
    const std::string journal = "{\n  \"state\": \"swapping\",\n  \"from\": \"0.3.0\",\n  \"to\": \"0.4.0\",\n  \"actions\": []\n}\n";
    update_tests::PutFile(dir / ".fm4update" / "journal.json", journal);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(r.problem == Problem::kCouldNotStart && f.fake.asked.empty() && update_tests::GetFile(dir / ".fm4update" / "journal.json") == journal, "release download: an earlier update's journal stays");
    fs::remove(dir / ".fm4update" / "journal.json", ec);
  }
  // A zip of the signed size that isn't the signed zip: the download can't tell, CheckReleaseZip does, RecoverUpdate clears it.
  {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    std::string changed = zip_bytes;
    changed[changed.size() / 2] ^= 1;
    f.fake.replies[zip_hop] = Body(changed);
    std::string why;
    {
      UpdateLock lock;
      lock.Acquire(dir, 0, &why);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
      Check(r.ok(), "release download: a changed zip of the right size comes down");
      ReleaseCheckInput in = r.check;
      in.setup_version = "0.4.0";
      CheckedRelease rel;
      Check(!CheckReleaseZip(in, rel, &why), "release download: ... and CheckReleaseZip refuses it (" + why + ")");
      Check(RecoverUpdate(lock, dir, UpdateControl{}).outcome == UpdateOutcome::kNothingChanged && Leftovers(dir) == 0, "release download: ... and RecoverUpdate clears it");
    }
    Check(AsItWas(dir, pristine, &why), "release download: ... the install is as it was " + why);
  }

  // A power cut: at every write of the three downloads, and at each step around them. The next start's recovery clears
  // it all, whatever was on the disk.
  {
    int cuts = 0, parts_seen = 0;
    for (int n = 1;; ++n) {
      Flow f;
      Prepare(f, pristine, dir, m, k);
      int at = 0;
      UpdateControl c;
      c.fault = [&](std::string_view, std::string_view) -> bool {
        if (++at == n) throw PowerCut{};
        return false;
      };
      bool cut = false;
      try {
        std::string w;
        UpdateLock lock;
        lock.Acquire(dir, 0, &w);
        DownloadRelease(lock, f.in, c);
      } catch (const PowerCut&) {
        cut = true;
      }
      if (!cut) break;
      ++cuts;
      for (fs::directory_iterator it(dir / ".fm4update", ec), end; !ec && it != end; it.increment(ec)) parts_seen += it->path().extension() == ".part" ? 1 : 0;
      std::string w;
      UpdateOutcome outcome = UpdateOutcome::kDamaged;
      {
        UpdateLock lock;
        lock.Acquire(dir, 0, &w);
        outcome = RecoverUpdate(lock, dir, UpdateControl{}).outcome;
      }
      if (!AsItWas(dir, pristine, &w)) {
        Check(false, "release download: a power cut at step " + std::to_string(n) + " wasn't cleared: " + w);
        break;
      }
      if (outcome != UpdateOutcome::kNothingChanged && outcome != UpdateOutcome::kNoUpdate) {
        Check(false, "release download: recovery after a power cut at step " + std::to_string(n) + " said something else");
        break;
      }
    }
    Check(cuts >= 10 && parts_seen >= 3, "release download: a power cut at each of " + std::to_string(cuts) + " steps, with " + std::to_string(parts_seen) + " .part files left behind, is cleared on the next start");
  }
  {  // What a crash leaves: the journal at downloading, a .part beside it, no list. Made by hand.
    update_tests::FreshCopy(pristine, dir);
    std::string w;
    {
      UpdateLock lock;
      lock.Acquire(dir, 0, &w);
      Check(BeginUpdate(lock, dir, "0.4.0", "0.5.0", UpdateControl{}, &w), "a crash mid-download: the journal");
    }
    update_tests::PutFile(dir / ".fm4update" / "FM4ever-0.5.0.zip.part", "half a zip");
    UpdateResult r;
    {
      UpdateLock lock;
      lock.Acquire(dir, 0, &w);
      r = RecoverUpdate(lock, dir, UpdateControl{});
    }
    Check(r.outcome == UpdateOutcome::kNothingChanged && AsItWas(dir, pristine, &w), "a crash mid-download: RecoverUpdate clears the .part and the journal " + w);
  }
}

// The pieces setup's screens stand on. RunUpdate itself
// takes the built-in key, so a test build proves it.
static void UpdateFlowTests(const fs::path& base) {
  const Key k = update_tests::MakeKey(7);
  const fs::path pristine = base / "pristine", dir = base / "install";
  update_tests::MakeOldInstall(pristine, k);
  const Made m = update_tests::MakeRelease(base / "release" / "FM4ever-0.5.0.zip", update_tests::NewSpec(), k);
  std::error_code ec;
  std::string why;

  // The list alone, for the confirm box: nothing stays, and the zip is never asked for.
  {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "preview: the lock");
    const ReleaseDownloadResult r = PreviewReleaseList(lock, f.in, UpdateControl{});
    Check(r.ok() && r.list.version == "0.5.0" && r.list.notes == std::vector<std::string>{"A note."}, "preview: the signed list " + r.error);
    Check(!ZipAsked(f), "preview: the zip is never asked for");
    Check(Leftovers(dir) == 0, "preview: nothing left but the lock");
    lock.Release();
    Check(AsItWas(dir, pristine, &why), "preview: the install is as it was " + why);
  }
  {
    Flow f;
    Prepare(f, pristine, dir, m, k);
    f.fake.replies["objects.githubusercontent.com/list?sig=1"] = Body(m.outer + " ");
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "preview: the lock");
    const ReleaseDownloadResult r = PreviewReleaseList(lock, f.in, UpdateControl{});
    Check(r.problem == Problem::kListRefused && Leftovers(dir) == 0, "preview: a changed list is refused, and leaves nothing");
  }
  {
    update_tests::Spec s = update_tests::NewSpec();
    s.min_setup = "0.5.0";
    const Made newer = update_tests::MakeRelease(base / "release2" / "FM4ever-0.5.0.zip", s, k);
    Flow f;
    Prepare(f, pristine, dir, newer, k);
    f.in.setup_version = "0.4.0";
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "preview: the lock");
    Check(PreviewReleaseList(lock, f.in, UpdateControl{}).problem == Problem::kSetupTooOld, "preview: a list this setup is too old for");
  }

  // A zip from a file: every file's hash, before the player answers.
  ReleaseCheckInput check;
  check.zip = m.zip;
  check.key = k.pub;
  check.installed_version = "0.4.0";
  check.setup_version = "0.4.0";
  CheckedRelease good;
  Check(CheckReleaseZip(check, good, &why) && VerifyReleaseZipFiles(good, UpdateControl{}, &why), "zip files: a good zip passes " + why);
  {
    update_tests::Spec s = update_tests::NewSpec();
    const std::string& path = s.files.front().path;
    std::string same_size = s.files.front().data;
    same_size[0] = same_size[0] == 'x' ? 'y' : 'x';
    s.zip_instead[path] = same_size;
    const Made bad = update_tests::MakeRelease(base / "release3" / "FM4ever-0.5.0.zip", s, k);
    ReleaseCheckInput in = check;
    in.zip = bad.zip;
    CheckedRelease rel;
    Check(CheckReleaseZip(in, rel, &why), "zip files: the directory of a changed file looks right");
    Check(!VerifyReleaseZipFiles(rel, UpdateControl{}, &why), "zip files: its hash doesn't: " + why);
  }
  {
    std::atomic<bool> stop{true};
    UpdateControl c;
    c.cancel = &stop;
    update_tests::Spec s = update_tests::NewSpec();
    s.files.front().data = std::string(100000, 'a');
    const Made big = update_tests::MakeRelease(base / "release4" / "FM4ever-0.5.0.zip", s, k);
    ReleaseCheckInput in = check;
    in.zip = big.zip;
    CheckedRelease rel;
    Check(CheckReleaseZip(in, rel, &why) && !VerifyReleaseZipFiles(rel, c, &why) && why == "cancelled", "zip files: a cancel stops the check");
  }

  // A start of setup. With no .fm4update there is nothing to look at: no lock, no folder made.
  update_tests::FreshCopy(pristine, dir);
  {
    UpdateLock lock;
    const UpdateSettleResult r = SettleUpdate(lock, dir, 0, UpdateHooks{});
    Check(r.outcome == UpdateOutcome::kNoUpdate && !lock.held() && !fs::exists(dir / ".fm4update", ec), "settle: no folder, no lock, nothing written");
  }
  {  // What a crash left behind with no journal goes.
    update_tests::PutFile(dir / ".fm4update" / "preview" / "release.json", "x");
    UpdateLock lock;
    const UpdateSettleResult r = SettleUpdate(lock, dir, 0, UpdateHooks{});
    Check(r.outcome == UpdateOutcome::kNoUpdate && !lock.held() && !fs::exists(dir / ".fm4update", ec), "settle: leftovers with no journal are cleared");
  }
  {  // Another setup holds the lock: nothing is looked at.
    UpdateLock held;
    Check(held.Acquire(dir, 0, &why), "settle: the other's lock");
    UpdateLock lock;
    const UpdateSettleResult r = SettleUpdate(lock, dir, 0, UpdateHooks{});
    Check(r.busy && !lock.held(), "settle: the lock held elsewhere says so");
  }
  Check(!fs::exists(dir / ".fm4update", ec), "settle: the folder goes with the last lock");
  const auto staged = [&](UpdateLock& lock) {
    CheckedRelease rel;
    UpdatePlan plan;
    return lock.Acquire(dir, 0, &why) && CheckReleaseZip(check, rel, &why) && PlanUpdate(dir, rel, plan, UpdateControl{}, &why) &&
           StageUpdate(lock, dir, rel, "0.4.0", plan, UpdateControl{}, &why);
  };
  {  // After a swap, the new setup's start finishes it, and holds the lock for the game code.
    UpdateLock lock;
    Check(staged(lock), "settle: staged " + why);
    Check(SwapUpdate(lock, dir, UpdateControl{}).outcome == UpdateOutcome::kNeedsFinish, "settle: swapped");
    lock.Release();
    UpdateLock second;
    const UpdateSettleResult r = SettleUpdate(second, dir, 0, UpdateHooks{});
    Check(r.outcome == UpdateOutcome::kNeedsGameCode && second.held(), "settle: finished, the lock kept for the game code");
    Check(r.summary.from == "0.4.0" && r.summary.to == "0.5.0" && r.summary.replaced > 0 && r.summary.total > 0 && r.summary.notes == std::vector<std::string>{"A note."},
          "settle: what the done page says");
    // No game installed yet: the update ends with no stamp, and the first install writes it.
    Check(CompleteUpdateWithoutGameCode(second, dir, UpdateControl{}, &why), "without game code: ends " + why);
    second.Release();
    Check(!fs::exists(dir / ".fm4update", ec) && !fs::exists(dir / "gamecode.stamp", ec) && !fs::exists(dir / "bin" / "gamecode.stamp", ec),
          "without game code: no journal, no stamp");
  }

  // A damaged journal: nothing is touched until the install is complete by the list beside it.
  update_tests::FreshCopy(pristine, dir);
  update_tests::PutFile(dir / ".fm4update" / "journal.json", "{\"state\": \"swa");
  update_tests::PutFile(dir / "inventory.json.fm4old", "an old copy");
  update_tests::PutFile(dir / "inventory.json", "part way between versions");  // not what the list beside it says
  {
    {
      UpdateLock lock;
      const UpdateSettleResult r = SettleUpdate(lock, dir, 0, UpdateHooks{});
      Check(r.outcome == UpdateOutcome::kDamaged && !lock.held() && fs::exists(dir / ".fm4update" / "journal.json", ec), "damaged: says so, and touches nothing");
    }
    // Unzipped by hand: every listed file with its list's hash.
    const fs::path new_tree = base / "new-tree";
    update_tests::MakeNewInstall(new_tree, pristine, update_tests::NewSpec(), k);
    fs::copy(new_tree, dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    UpdateLock lock;
    const UpdateSettleResult r = SettleUpdate(lock, dir, 0, UpdateHooks{});
    Check(r.outcome == UpdateOutcome::kNoUpdate && !fs::exists(dir / ".fm4update", ec) && !fs::exists(dir / "inventory.json.fm4old", ec), "damaged: complete by its list, the journal and old copies go");
    fs::remove_all(new_tree, ec);
  }

  // The space estimate: only what differs from the installed list, the zip, and the game code unless it doesn't change.
  {
    ReleaseList list;
    list.game_code = "none";
    list.files.push_back({"a", 1000, std::string(64, 'a'), false, "changed"});
    const fs::path empty = base / "empty";
    fs::create_directories(empty, ec);
    Check(UpdateSpaceEstimate(empty, list, 500) == 1500, "space estimate: no installed list counts every file");
    list.game_code = "kit";
    Check(UpdateSpaceEstimate(empty, list, 0) == 1000 + kGameBuildBytes, "space estimate: the game-code build");
  }

  // Which process runs from where. This one, from this file; the same name elsewhere isn't it.
  {
#ifdef _WIN32
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    Check(ProcessRunningFrom(fs::path(self)), "process: this one runs from its file");
    Check(!ProcessRunningFrom(fs::path(self), true), "process: not counting itself");
    Check(!ProcessRunningFrom(base / fs::path(self).filename()), "process: the same name from another folder doesn't count");
#endif
  }
}

// ----: only the changed entries, by ranges (release_partial.h) ----

// Bytes that don't compress, so the zip's sizes are the files'.
static std::string Noise(size_t n, uint32_t seed) {
  std::string s(n, '\0');
  uint32_t x = seed;
  for (char& c : s) {
    x = x * 1664525u + 1013904223u;
    c = char(x >> 24);
  }
  return s;
}

// The bulk of a release that rarely changes, as python\ and gamebuild\ are.
static std::vector<update_tests::SpecFile> BigFiles() {
  return {{"python/big1.bin", Noise(300000, 1)}, {"gamebuild/big2.bin", Noise(300000, 2)}, {"art/big3.bin", Noise(300000, 3)}};
}

static update_tests::Spec PartialSpec() {
  update_tests::Spec s = update_tests::NewSpec();
  for (const update_tests::SpecFile& f : BigFiles()) s.files.push_back(f);
  return s;
}

const char* const kZipHop = "release-assets.githubusercontent.com/zip?sig=2";

// Prepare, with the zip also answering byte ranges, and the input asking for only what changed.
static void PreparePartial(Flow& f, const fs::path& pristine, const fs::path& dir, const Made& m, const Key& k) {
  Prepare(f, pristine, dir, m, k);
  f.in.partial = true;
  f.in.setup_version = "0.4.0";
  Served s;
  s.bytes = update_tests::GetFile(m.zip);
  f.fake.files[kZipHop] = s;
}

// From DownloadRelease's result to the end, as RunUpdate does it: "" when it went through, else where it stopped.
static std::string ApplyDownload(UpdateLock& lock, const fs::path& dir, const ReleaseDownloadResult& r) {
  std::string why;
  CheckedRelease rel;
  UpdatePlan plan;
  if (r.partial) {
    rel = r.release;
    plan = r.plan;
  } else {
    ReleaseCheckInput in = r.check;
    in.setup_version = "0.4.0";
    if (!CheckReleaseZip(in, rel, &why)) {
      RecoverUpdate(lock, dir, UpdateControl{});
      return "check: " + why;
    }
    if (!PlanUpdate(dir, rel, plan, UpdateControl{}, &why)) return "plan: " + why;
  }
  if (!StageUpdate(lock, dir, rel, "0.4.0", plan, UpdateControl{}, &why)) return "stage: " + why;
  const UpdateResult sw = SwapUpdate(lock, dir, UpdateControl{});
  if (sw.outcome != UpdateOutcome::kNeedsFinish) return "swap: " + sw.error;
  const UpdateResult fin = FinishUpdate(lock, dir, UpdateControl{});
  if (fin.outcome != UpdateOutcome::kNeedsGameCode) return "finish: " + fin.error;
  if (!CompleteUpdate(lock, dir, update_tests::KitOf(dir), UpdateControl{}, &why)) return "complete: " + why;
  return {};
}

static size_t CountOf(const std::vector<std::string>& v, const std::string& prefix) {
  return size_t(std::count_if(v.begin(), v.end(), [&](const std::string& s) { return s.rfind(prefix, 0) == 0; }));
}

static std::set<std::string> NamesOf(const std::map<std::string, ZipEntry>& m) {
  std::set<std::string> s;
  for (const auto& [name, e] : m) s.insert(name);
  return s;
}

static void PartialTests(const fs::path& base) {
  using S = DownloadStatus;
  const Key k = update_tests::MakeKey(7);
  const fs::path pristine = base / "pristine", dir = base / "install", new_tree = base / "new-tree";
  update_tests::MakeOldInstall(pristine, k, BigFiles());
  const update_tests::Spec spec = PartialSpec();
  const Made m = update_tests::MakeRelease(base / "release" / "FM4ever-0.5.0.zip", spec, k);
  update_tests::MakeNewInstall(new_tree, pristine, spec, k);
  const std::string zip_bytes = update_tests::GetFile(m.zip);
  const uint64_t zip_size = zip_bytes.size();
  const std::string hop = kZipHop;
  std::error_code ec;
  std::string why;

  // --- the pure parts ---
  {
    const std::vector<ZipSpan> merged = MergeSpans({{500, 10}, {0, 100}, {150, 50}, {100000, 5}, {490, 20}}, 64);
    Check(merged == std::vector<ZipSpan>{{0, 200}, {490, 20}, {100000, 5}}, "partial: spans in order, joined when close, apart when not");
    Check(MergeSpans({{0, 100}, {100 + kPartialMergeGap, 1}}, kPartialMergeGap).size() == 1 &&
              MergeSpans({{0, 100}, {101 + kPartialMergeGap, 1}}, kPartialMergeGap).size() == 2,
          "partial: the merge gap");
    Check(PartialWorthIt(90, 100) && !PartialWorthIt(91, 100) && !PartialWorthIt(0, 0), "partial: worth it up to 90 % of the zip");
    std::vector<ZipEntry> entries;
    ZipDirectoryInfo info;
    const ZipReadAt read = [&](uint64_t off, void* d, size_t n) {
      if (off + n > zip_size) return false;
      std::memcpy(d, zip_bytes.data() + off, n);
      return true;
    };
    Check(ParseZipDirectory(zip_size, read, entries, &info, &why) && entries.size() == spec.files.size() + 2, "partial: the directory from a reader " + why);
    std::map<std::string, ZipSpan> spans;
    Check(ZipEntrySpans(entries, info, spans, &why) && spans.size() == entries.size(), "partial: every entry has its span " + why);
    uint64_t sum = 0;
    for (const auto& [n, s] : spans) sum += s.size;
    Check(sum == info.cd_offset, "partial: the spans cover the zip up to its directory, each byte once");
    std::vector<ZipEntry> overlap = entries;
    overlap[1].local_offset = overlap[0].local_offset + 10;
    bool refused = !ZipEntrySpans(overlap, info, spans, &why);
    Check(refused, "partial: entries that overlap are refused (" + why + ")");
    std::vector<ZipEntry> big = entries;
    big[0].compressed += 1000000;
    refused = !ZipEntrySpans(big, info, spans, &why);
    Check(refused, "partial: an entry larger than its place is refused (" + why + ")");
    std::vector<ZipEntry> outside = entries;
    outside.back().local_offset = info.cd_offset + 5;
    refused = !ZipEntrySpans(outside, info, spans, &why);
    Check(refused, "partial: an entry past the directory is refused (" + why + ")");
  }

  // --- the range reader on its own ---
  {
    const std::string url = std::string(kDownloads) + "v0.5.0/FM4ever-0.5.0.zip";
    const auto serve = [&](FakeTransport& fake) {
      fake.replies[KeyOf("FM4ever-0.5.0.zip")] = Redirect("https://" + hop);
      Served s;
      s.bytes = zip_bytes;
      fake.files[hop] = s;
    };
    const auto options = [&](FakeTransport& fake) {
      RangeReaderOptions o;
      o.url = url;
      o.total = zip_size;
      o.transport = &fake;
      return o;
    };
    std::string got;
    const auto sink = [&](const void* p, size_t n) {
      got.append(static_cast<const char*>(p), n);
      return true;
    };
    {
      FakeTransport fake;
      serve(fake);
      HttpsRangeReader r(options(fake));
      Check(r.Read(100, 5000, sink, &why) == S::kOk && got == zip_bytes.substr(100, 5000), "range reader: a range " + why);
      got.clear();
      Check(r.Read(zip_size - 10, 10, sink, &why) == S::kOk && got == zip_bytes.substr(size_t(zip_size - 10)), "range reader: the last bytes " + why);
      Check(r.requests() == 2 && r.bytes() == 5010 &&
                r.hosts() == std::vector<std::string>{"github.com", "release-assets.githubusercontent.com", "release-assets.githubusercontent.com"},
            "range reader: the redirect's target is asked directly the second time");
      Check(fake.ranges.back() == hop + " " + std::to_string(zip_size - 10) + "-" + std::to_string(zip_size - 1), "range reader: the Range header as HTTP writes it");
      Check(r.Read(zip_size - 10, 11, sink, &why) == S::kNoRange && r.requests() == 2, "range reader: a range past the signed size isn't asked for");
    }
    const auto one = [&](const std::function<void(FakeTransport&, RangeReaderOptions&)>& tweak, S want, const std::string& what, int reads = 1) {
      FakeTransport fake;
      serve(fake);
      RangeReaderOptions o = options(fake);
      tweak(fake, o);
      HttpsRangeReader r(o);
      S s = S::kOk;
      for (int i = 0; i < reads && s == S::kOk; ++i) {
        got.clear();
        s = r.Read(uint64_t(1000 * i), 1000, sink, &why);
      }
      Check(s == want, what + " (" + DownloadStatusName(s) + ": " + why + ")");
    };
    one([](FakeTransport& f, RangeReaderOptions&) { f.files[kZipHop].ignore_range = true; }, S::kNoRange, "range reader: a server that ignores Range (200) is kNoRange");
    one([](FakeTransport& f, RangeReaderOptions&) { f.files[kZipHop].bytes += "x"; }, S::kChanged, "range reader: a file of another size than the signed one is kChanged");
    one([&](FakeTransport&, RangeReaderOptions& o) { o.total = zip_size + 100; }, S::kChanged, "range reader: a file shorter than signed is kChanged (its total)");
    one(
        [](FakeTransport& f, RangeReaderOptions&) {
          f.on_open = [](FakeTransport& t, const std::string& key, const ByteRange*) {
            if (key == kZipHop && CountOf(t.asked, kZipHop) == 2) t.files[kZipHop].etag = "\"another\"";
          };
        },
        S::kChanged, "range reader: an ETag that changes between two ranges is kChanged", 2);
    one([](FakeTransport& f, RangeReaderOptions&) { f.files[kZipHop].cut = 10; }, S::kTruncated, "range reader: a range that comes short is kTruncated");
    one([](FakeTransport& f, RangeReaderOptions&) { f.files[kZipHop].status_instead = 403; }, S::kHttpStatus, "range reader: a 403 from the start is kHttpStatus");
    one([](FakeTransport& f, RangeReaderOptions&) { f.replies[KeyOf("FM4ever-0.5.0.zip")] = Redirect("https://evil.example/zip"); }, S::kHostRefused,
        "range reader: a redirect off the host list is refused");
    one(
        [](FakeTransport& f, RangeReaderOptions&) {
          // The signed address expires after the first range: the first address is asked again, and sends a new one.
          f.on_open = [](FakeTransport& t, const std::string& key, const ByteRange*) {
            if (key == kZipHop && CountOf(t.asked, kZipHop) == 2) {
              t.files[kZipHop].status_instead = 403;
              t.replies[KeyOf("FM4ever-0.5.0.zip")] = Redirect("https://release-assets.githubusercontent.com/zip?sig=3");
              t.files["release-assets.githubusercontent.com/zip?sig=3"] = t.files[kZipHop];
              t.files["release-assets.githubusercontent.com/zip?sig=3"].status_instead = 0;
            }
          };
        },
        S::kOk, "range reader: an address that expired is asked for again from the first", 3);
    {
      std::atomic<bool> stop{true};
      one([&](FakeTransport&, RangeReaderOptions& o) { o.cancel = &stop; }, S::kCancelled, "range reader: cancelled");
    }
    {
      FakeTransport fake;
      serve(fake);
      HttpsRangeReader r(options(fake));
      Check(r.Read(0, 1000, [](const void*, size_t) { return false; }, &why) == S::kDisk, "range reader: a sink that can't write is kDisk");
    }
  }

  // --- the whole way, by DownloadRelease ---
  const auto open_lock = [&](UpdateLock& lock) {
    std::string w;
    const bool ok = lock.Acquire(dir, 0, &w);
    Check(ok, "partial: the lock " + w);
  };
  const std::set<std::string> changed = {"FM4ever.exe", "FM4ever-Setup.exe", "rexruntime.dll", "fm4.toml", "python/new/added.py", "art/empty.bin"};
  uint64_t typical = 0;
  {  // A new file, a changed file and a retired one; only their entries come down, and the update goes through.
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    uint64_t seen = 0, seen_total = 0;
    UpdateControl c;
    c.progress = [&](uint64_t done, uint64_t total) {
      seen = done;
      seen_total = total;
    };
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, c);
    typical = r.downloaded;
    Check(r.ok() && r.partial && r.partial_why.empty(), "partial: a good one " + r.error + r.partial_why);
    Check(r.downloaded > 0 && r.downloaded < zip_size / 3, "partial: " + std::to_string(r.downloaded) + " of " + std::to_string(zip_size) + " bytes came down");
    Check(seen == r.downloaded && seen_total == r.downloaded, "partial: the progress is the partial download's, to its end");
    Check(CountOf(f.fake.asked, hop) == CountOf(f.fake.ranges, hop) && r.requests == int(CountOf(f.fake.ranges, hop)) && r.requests <= 5,
          "partial: every request for the zip was for a range, " + std::to_string(r.requests) + " of them");
    Check(!fs::exists(dir / ".fm4update" / "FM4ever-0.5.0.zip", ec) && r.release.zip == dir / ".fm4update" / "FM4ever-0.5.0.parts" && fs::exists(r.release.zip, ec),
          "partial: the parts file, never the whole zip");
    Check(NamesOf(r.release.entries) == changed, "partial: only the changed and new files' entries can be staged");
    Check(r.list.version == "0.5.0" && r.release.list.files == r.list.files, "partial: the list inside agrees with the one beside");
    const std::string applied = ApplyDownload(lock, dir, r);
    Check(applied.empty(), "partial: the update goes through " + applied);
    lock.Release();
    std::string w;
    Check(!fs::exists(dir / ".fm4update", ec) && SameTree(dir, new_tree, &w), "partial: the new version, complete " + w);
    Check(update_tests::GetFile(dir / "python" / "new" / "added.py") == "an added file" && !fs::exists(dir / "python" / "old_mod.py", ec) &&
              !fs::exists(dir / "oldpkg", ec) && update_tests::GetFile(dir / "FM4ever.exe") == "NEW game",
          "partial: the new file is there, the changed one new, the retired and dropped ones gone");
  }
  {  // The confirm box's estimate: about what came down.
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = PreviewReleaseList(lock, f.in, UpdateControl{});
    Check(r.ok() && r.partial && r.download_size >= typical / 2 && r.download_size <= typical * 2,
          "preview: the box's download, " + std::to_string(r.download_size) + " bytes, is about the real " + std::to_string(typical) + " " + r.partial_why);
    Check(Leftovers(dir) == 0, "preview: the estimate writes nothing");
    lock.Release();
    f.fake.files[hop].ignore_range = true;
    UpdateLock lock2;
    open_lock(lock2);
    const ReleaseDownloadResult r2 = PreviewReleaseList(lock2, f.in, UpdateControl{});
    Check(r2.ok() && !r2.partial && r2.download_size == zip_size, "preview: a server without ranges, the whole zip");
    lock2.Release();
    fs::remove(dir / "release.json", ec);
    f.fake.files[hop].ignore_range = false;
    UpdateLock lock3;
    open_lock(lock3);
    const ReleaseDownloadResult r3 = PreviewReleaseList(lock3, f.in, UpdateControl{});
    Check(r3.ok() && !r3.partial && r3.download_size == zip_size, "preview: no installed list, every file counts: the whole zip");
  }

  // The whole zip instead, and the update still goes through.
  const auto whole = [&](const std::function<void(Flow&, UpdateControl&)>& setup, const std::string& expect_why, const std::string& what) {
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    UpdateControl c;
    uint64_t seen_total = 0;
    c.progress = [&](uint64_t, uint64_t total) { seen_total = total; };
    setup(f, c);
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, c);
    Check(r.ok() && !r.partial && r.partial_why.find(expect_why) != std::string::npos, what + ": the whole zip instead (" + r.error + r.partial_why + ")");
    Check(seen_total == zip_size && r.downloaded == zip_size, what + ": the progress shows the whole download");
    Check(!fs::exists(dir / ".fm4update" / "FM4ever-0.5.0.parts", ec) && !fs::exists(dir / ".fm4update" / "FM4ever-0.5.0.lists", ec), what + ": nothing of the parts is left");
    const std::string applied = ApplyDownload(lock, dir, r);
    lock.Release();
    std::string w;
    Check(applied.empty() && SameTree(dir, new_tree, &w), what + ": the update goes through " + applied + w);
  };
  whole([](Flow& f, UpdateControl&) { f.fake.files[kZipHop].ignore_range = true; }, "no-range", "partial: a server without Range");
  whole(
      [](Flow& f, UpdateControl&) {
        f.fake.on_open = [](FakeTransport& t, const std::string& key, const ByteRange*) {
          if (key == kZipHop && CountOf(t.asked, kZipHop) == 3) t.files[kZipHop].etag = "\"re-uploaded\"";
        };
      },
      "changed", "partial: the file's ETag changes part-way");
  whole(
      [](Flow&, UpdateControl& c) {
        auto n = std::make_shared<int>(0);
        c.fault = [n](std::string_view p, std::string_view) { return p == "range-read" && ++*n == 3; };
      },
      "network", "partial: a range fails part-way");
  {  // Everything changed (an install with none of the files): most of the zip, so the whole of it.
    const fs::path fresh = base / "fresh";
    for (const char* d : update_tests::kDlls) update_tests::PutFile(fresh / d, std::string("built ") + d);  // built by setup, never in a release
    Flow f;
    PreparePartial(f, fresh, dir, m, k);
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(r.ok() && !r.partial && r.partial_why.find("most of the zip") != std::string::npos, "partial: everything changed: the whole zip (" + r.error + r.partial_why + ")");
    const std::string applied = ApplyDownload(lock, dir, r);
    lock.Release();
    bool all = applied.empty();
    for (const update_tests::SpecFile& sf : spec.files) all = all && update_tests::GetFile(dir / PathFromUtf8(sf.path)) == sf.data;
    Check(all, "partial: everything changed: every file is the release's " + applied);
  }
  {  // Nothing changed: the directory and the list inside, no file's entry.
    Flow f;
    PreparePartial(f, new_tree, dir, m, k);
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(r.ok() && r.partial && r.release.entries.empty() && r.plan.unchanged == spec.files.size(), "partial: nothing changed: no file's entry is fetched " + r.error);
    Check(r.downloaded < kZipTailBytes + 16384, "partial: nothing changed: " + std::to_string(r.downloaded) + " bytes, the directory and the list");
    const std::string applied = ApplyDownload(lock, dir, r);
    lock.Release();
    std::string w;
    Check(applied.empty() && SameTree(dir, new_tree, &w), "partial: nothing changed: it goes through, the install the same " + applied + w);
  }
  {  // fm4.toml, replace = always: the player's edit is in the install, the release's own is unchanged. Setup reads the
     // install, not the list, so its entry comes down and the edit is kept as fm4.toml.old.
    update_tests::Spec s = PartialSpec();
    for (update_tests::SpecFile& sf : s.files) {
      if (sf.path == "fm4.toml") sf.data = "old settings";
    }
    const Made same = update_tests::MakeRelease(base / "release-toml" / "FM4ever-0.5.0.zip", s, k);
    Flow f;
    PreparePartial(f, pristine, dir, same, k);
    update_tests::PutFile(dir / "fm4.toml", "the player's own settings");
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(r.ok() && r.partial && r.release.entries.count("fm4.toml") && r.plan.settings_kept, "partial: an edited fm4.toml is fetched again " + r.error);
    const std::string applied = ApplyDownload(lock, dir, r);
    lock.Release();
    Check(applied.empty() && update_tests::GetFile(dir / "fm4.toml") == "old settings" && update_tests::GetFile(dir / "fm4.toml.old") == "the player's own settings",
          "partial: fm4.toml is the release's, the edit kept as fm4.toml.old " + applied);
    // Not edited and not changed: nothing to fetch for it.
    Flow f2;
    PreparePartial(f2, pristine, dir, same, k);
    UpdateLock lock2;
    open_lock(lock2);
    const ReleaseDownloadResult r2 = DownloadRelease(lock2, f2.in, UpdateControl{});
    Check(r2.ok() && r2.partial && !r2.release.entries.count("fm4.toml"), "partial: an fm4.toml as the list has it isn't fetched");
    RecoverUpdate(lock2, dir, UpdateControl{});
  }

  // Refused, the install as it was.
  {  // An entry whose bytes aren't the signed list's (the same size): it comes down, and staging refuses it.
    update_tests::Spec s = PartialSpec();
    s.zip_instead["FM4ever.exe"] = "NEW gamX";
    const Made bad = update_tests::MakeRelease(base / "release-bad" / "FM4ever-0.5.0.zip", s, k);
    Flow f;
    PreparePartial(f, pristine, dir, bad, k);
    std::string w;
    {
      UpdateLock lock;
      open_lock(lock);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
      Check(r.ok() && r.partial, "partial: a changed entry comes down: its directory looks right");
      const std::string applied = ApplyDownload(lock, dir, r);
      Check(applied.find("stage:") == 0 && applied.find("list says") != std::string::npos, "partial: ... and staging refuses it: " + applied);
      Check(Leftovers(dir) == 0, "partial: ... nothing is left but the lock");
    }
    Check(AsItWas(dir, pristine, &w), "partial: ... the install is as it was " + w);
  }
  {  // Another zip served part-way through (re-uploaded, another size): the whole zip, which isn't the signed one.
    update_tests::Spec s = PartialSpec();
    s.files.front().data = "NEW game, made again";
    const Made other = update_tests::MakeRelease(base / "release-other" / "FM4ever-0.5.0.zip", s, k);
    const std::string other_bytes = update_tests::GetFile(other.zip);
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    f.fake.on_open = [other_bytes](FakeTransport& t, const std::string& key, const ByteRange*) {
      if (key == kZipHop && CountOf(t.asked, kZipHop) == 3) {
        t.files[kZipHop].bytes = other_bytes;
        t.files[kZipHop].etag = "\"re-uploaded\"";
      }
    };
    std::string w;
    {
      UpdateLock lock;
      open_lock(lock);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
      const std::string applied = r.ok() ? ApplyDownload(lock, dir, r) : r.error;
      Check(!r.partial && (!r.ok() || !applied.empty()), "partial: the zip changes part-way: refused (" + applied + ")");
      if (!r.ok()) Check(Leftovers(dir) == 0, "partial: ... nothing left but the lock");
    }
    Check(AsItWas(dir, pristine, &w), "partial: ... the install is as it was " + w);
  }
  {  // The list inside the zip says another version than the one beside it (same size): refused, never staged.
    update_tests::Spec s = PartialSpec();
    s.edit_inner = [](std::string& t) { t.replace(t.find("\"0.5.0\""), 7, "\"0.5.1\""); };
    const Made liar = update_tests::MakeRelease(base / "release-liar" / "FM4ever-0.5.0.zip", s, k);
    Flow f;
    PreparePartial(f, pristine, dir, liar, k);
    std::string w;
    {
      UpdateLock lock;
      open_lock(lock);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
      Check(r.problem == Problem::kListRefused && Leftovers(dir) == 0, "partial: a list inside that isn't the one beside it is refused " + r.error);
    }
    Check(AsItWas(dir, pristine, &w), "partial: ... the install is as it was " + w);
  }
  {  // Not newer: refused as CheckReleaseZip refuses it, unless allowed.
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    f.in.from = "0.5.0";
    f.in.to = "0.5.0";
    {
      UpdateLock lock;
      open_lock(lock);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
      Check(r.problem == Problem::kListRefused && r.not_newer && Leftovers(dir) == 0, "partial: the same version is refused as not newer " + r.error);
    }
    f.in.allow_not_newer = true;
    UpdateLock lock;
    open_lock(lock);
    const ReleaseDownloadResult r = DownloadRelease(lock, f.in, UpdateControl{});
    Check(r.ok() && r.partial && r.release.not_newer, "partial: ... and goes on when allowed " + r.error);
    RecoverUpdate(lock, dir, UpdateControl{});
  }
  {  // Cancelled part-way: nothing left.
    std::atomic<bool> stop{false};
    Flow f;
    PreparePartial(f, pristine, dir, m, k);
    UpdateControl c;
    c.cancel = &stop;
    c.fault = [&](std::string_view p, std::string_view) {
      if (p == "range-write") stop = true;
      return false;
    };
    std::string w;
    {
      UpdateLock lock;
      open_lock(lock);
      const ReleaseDownloadResult r = DownloadRelease(lock, f.in, c);
      Check(r.problem == Problem::kTransfer && r.transfer == S::kCancelled && Leftovers(dir) == 0, "partial: cancelled part-way, nothing left " + r.error);
    }
    Check(AsItWas(dir, pristine, &w), "partial: ... the install is as it was " + w);
  }
  {  // A power cut at every step of a partial download: the next start clears it all.
    int cuts = 0, parts_seen = 0;
    for (int n = 1;; ++n) {
      Flow f;
      PreparePartial(f, pristine, dir, m, k);
      int at = 0;
      UpdateControl c;
      c.fault = [&](std::string_view, std::string_view) -> bool {
        if (++at == n) throw PowerCut{};
        return false;
      };
      bool cut = false;
      try {
        UpdateLock lock;
        lock.Acquire(dir, 0, &why);
        DownloadRelease(lock, f.in, c);
      } catch (const PowerCut&) {
        cut = true;
      }
      if (!cut) break;
      ++cuts;
      parts_seen += fs::exists(dir / ".fm4update" / "FM4ever-0.5.0.parts", ec) ? 1 : 0;
      UpdateOutcome outcome = UpdateOutcome::kDamaged;
      {
        UpdateLock lock;
        lock.Acquire(dir, 0, &why);
        outcome = RecoverUpdate(lock, dir, UpdateControl{}).outcome;
      }
      std::string w;
      if (!AsItWas(dir, pristine, &w) || (outcome != UpdateOutcome::kNothingChanged && outcome != UpdateOutcome::kNoUpdate)) {
        Check(false, "partial: a power cut at step " + std::to_string(n) + " wasn't cleared: " + w);
        break;
      }
    }
    Check(cuts >= 10 && parts_seen >= 1, "partial: a power cut at each of " + std::to_string(cuts) + " steps is cleared on the next start");
  }
  fs::remove_all(new_tree, ec);
}

static void Run(const fs::path& repo, const fs::path& scratch) {
  const fs::path base = scratch / "release_download";
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  AddressTests();
  TransferTests(base / "transfer");
  AssetTests(repo);
  ReleaseFlowTests(base);
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  UpdateFlowTests(base);
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  PartialTests(base);
  fs::remove_all(base, ec);
}

}  // namespace download_tests

// ----: the update on Linux, its logic apart from the system's calls (these run on every platform) ----

namespace linux_update_tests {

// A made-up libcurl with the multi interface: answers by address from a table, header lines and body in pieces, honours
// CURL_WRITEFUNC_PAUSE as libcurl does (keeps the bytes, gives them again once unpaused). No network.
namespace fake {
using Fn = size_t (*)(char*, size_t, size_t, void*);
struct Reply {
  std::string headers;  // the header block as it comes, status lines and the blank line included
  std::string body;
  int result = 0;       // the CURLcode the transfer ends in, after the body
  bool hang = false;    // nothing ever comes
};
struct Easy {
  std::string url, range;
  Fn header = nullptr, write = nullptr;
  void *header_data = nullptr, *write_data = nullptr;
  char* error = nullptr;
  std::vector<std::string>* headers = nullptr;
  bool started = false, done = false, reported = false, paused = false;
  size_t body_at = 0;
  int result = 0;
  Reply reply;
  CurlMessage msg{};
};
struct State {
  std::map<std::string, Reply> replies;
  std::vector<std::string> urls, ranges, user_agents, protocols;
  std::vector<std::vector<std::string>> header_lists;
  std::map<int, long> longs;
  std::vector<Easy*> added;
  int pauses = 0, cleanups = 0, removes = 0, lists_freed = 0;
};
static State* g = nullptr;
static int GlobalInit(long) { return 0; }
static void* EasyInit() { return new Easy; }
static int EasySetopt(void* h, int option, ...) {
  Easy* e = static_cast<Easy*>(h);
  va_list ap;
  va_start(ap, option);
  if (option >= 20000) {
    Fn fn = va_arg(ap, Fn);
    if (option == curl::kOptHeaderFunction) e->header = fn;
    else e->write = fn;
  } else if (option >= 10000) {
    void* p = va_arg(ap, void*);
    switch (option) {
      case curl::kOptUrl: e->url = static_cast<const char*>(p); break;
      case curl::kOptRange: e->range = static_cast<const char*>(p); break;
      case curl::kOptHeaderData: e->header_data = p; break;
      case curl::kOptWriteData: e->write_data = p; break;
      case curl::kOptErrorBuffer: e->error = static_cast<char*>(p); break;
      case curl::kOptHttpHeader: e->headers = static_cast<std::vector<std::string>*>(p); break;
      case curl::kOptUserAgent: g->user_agents.push_back(static_cast<const char*>(p)); break;
      case curl::kOptProtocolsStr: g->protocols.push_back(static_cast<const char*>(p)); break;
      default: break;
    }
  } else {
    g->longs[option] = va_arg(ap, long);
  }
  va_end(ap);
  return 0;
}
static int EasyPerform(void*) { return 1; }
static int EasyGetinfo(void*, int, ...) { return 1; }
static void EasyCleanup(void* h) {
  ++g->cleanups;
  delete static_cast<Easy*>(h);
}
static const char* EasyStrerror(int code) { return code == 6 ? "Couldn't resolve host name" : code == 60 ? "SSL peer certificate was not OK" : "an error"; }
static void* SlistAppend(void* list, const char* text) {
  auto* l = list ? static_cast<std::vector<std::string>*>(list) : new std::vector<std::string>;
  l->push_back(text);
  return l;
}
static void SlistFreeAll(void* list) {
  ++g->lists_freed;
  delete static_cast<std::vector<std::string>*>(list);
}
static int EasyPause(void* h, int bitmask) {
  if (bitmask == curl::kPauseContinue) static_cast<Easy*>(h)->paused = false;
  return 0;
}
static void* MultiInit() { return g; }
static int MultiAdd(void*, void* h) {
  Easy* e = static_cast<Easy*>(h);
  g->added.push_back(e);
  g->urls.push_back(e->url);
  g->ranges.push_back(e->range);
  g->header_lists.push_back(e->headers ? *e->headers : std::vector<std::string>{});
  const auto it = g->replies.find(e->url);
  if (it != g->replies.end()) e->reply = it->second;
  else e->reply.headers = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
  return 0;
}
static int MultiRemove(void*, void* h) {
  ++g->removes;
  g->added.erase(std::remove(g->added.begin(), g->added.end(), static_cast<Easy*>(h)), g->added.end());
  return 0;
}
static int MultiPerform(void*, int* running) {
  *running = 0;
  for (Easy* e : g->added) {
    if (e->done) continue;
    ++*running;
    if (e->reply.hang) continue;
    if (!e->started) {
      e->started = true;
      // One header line a call, as libcurl gives them.
      const std::string& h = e->reply.headers;
      for (size_t at = 0; at < h.size();) {
        const size_t end = h.find('\n', at);
        const size_t n = (end == std::string::npos ? h.size() : end + 1) - at;
        std::string line = h.substr(at, n);
        e->header(line.data(), 1, line.size(), e->header_data);
        at += n;
      }
    }
    // Body in libcurl's 16 KB pieces, as many as it has, until paused.
    while (!e->paused && e->body_at < e->reply.body.size()) {
      const size_t n = std::min<size_t>(16384, e->reply.body.size() - e->body_at);
      const size_t took = e->write(e->reply.body.data() + e->body_at, 1, n, e->write_data);
      if (took == curl::kWritePause) {
        e->paused = true;
        ++g->pauses;
        break;
      }
      if (took != n) {
        e->done = true;
        e->result = curl::kWriteError;
        break;
      }
      e->body_at += n;
    }
    if (!e->paused && !e->done && e->body_at == e->reply.body.size()) {
      e->done = true;
      e->result = e->reply.result;
      if (e->result && e->error) std::snprintf(e->error, curl::kErrorSize, "%s", EasyStrerror(e->result));
    }
  }
  return 0;
}
static int MultiWait(void*, void*, unsigned, int timeout_ms, int* numfds) {
  *numfds = 0;
  std::this_thread::sleep_for(std::chrono::milliseconds(std::min(timeout_ms, 2)));
  return 0;
}
static void* MultiInfoRead(void*, int* left) {
  *left = 0;
  for (Easy* e : g->added) {
    if (e->done && !e->reported) {
      e->reported = true;
      e->msg.msg = curl::kMsgDone;
      e->msg.easy_handle = e;
      e->msg.data.result = e->result;
      return &e->msg;
    }
  }
  return nullptr;
}
static int MultiCleanup(void*) { return 0; }
static CurlApi Api() {
  CurlApi a;
  a.global_init = &GlobalInit;
  a.easy_init = &EasyInit;
  a.easy_setopt = &EasySetopt;
  a.easy_perform = &EasyPerform;
  a.easy_getinfo = &EasyGetinfo;
  a.easy_cleanup = &EasyCleanup;
  a.easy_strerror = &EasyStrerror;
  a.slist_append = &SlistAppend;
  a.slist_free_all = &SlistFreeAll;
  a.easy_pause = &EasyPause;
  a.multi_init = &MultiInit;
  a.multi_add_handle = &MultiAdd;
  a.multi_remove_handle = &MultiRemove;
  a.multi_perform = &MultiPerform;
  a.multi_wait = &MultiWait;
  a.multi_info_read = &MultiInfoRead;
  a.multi_cleanup = &MultiCleanup;
  return a;
}
static Reply Ok(const std::string& body, const std::string& extra = "") {
  Reply r;
  r.headers = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + extra + "\r\n";
  r.body = body;
  return r;
}
}  // namespace fake

static std::string Pattern(size_t n) {
  std::string s(n, '\0');
  for (size_t i = 0; i < n; ++i) s[i] = char((i * 131u + (i >> 11)) & 0xFF);
  return s;
}

// The libcurl transport through the real HttpsDownload and HttpsRangeReader (https_download.cpp), on the fake library.
static void CurlDownloadTests(const fs::path& base) {
  using S = DownloadStatus;
  std::error_code ec;
  fs::create_directories(base, ec);
  const CurlApi api = fake::Api();
  CurlApi no_multi = api;
  no_multi.multi_perform = nullptr;
  Check(!MakeCurlTransport(no_multi) && MakeCurlTransport(api), "curl download: a libcurl without the multi functions gives no transport");
  const std::string start = "https://github.com/fm4ever-test/fm4ever/releases/download/v0.7.1/FM4ever-0.7.1-linux.zip";
  const std::string hop = "https://release-assets.githubusercontent.com/x?sig=1&se=2";
  const fs::path dest = base / "got.zip";
  const auto fetch = [&](uint64_t cap, bool exact, const std::atomic<bool>* cancel = nullptr, int stall = kDownloadStallMs) {
    std::unique_ptr<DownloadTransport> t = MakeCurlTransport(api);
    DownloadRequest q;
    q.url = start;
    q.dest = dest;
    q.max_bytes = cap;
    q.exact_size = exact;
    q.transport = t.get();
    q.cancel = cancel;
    q.stall_ms = stall;
    return HttpsDownload(q);
  };
  {
    fake::State s;
    fake::g = &s;
    const std::string body = Pattern(200000);
    fake::Reply r302;
    r302.headers = "HTTP/1.1 302 Found\r\nLocation: " + hop + "\r\nContent-Length: 0\r\n\r\n";
    s.replies[start] = r302;
    s.replies[hop] = fake::Ok(body, "ETag: \"abc\"\r\n");
    const DownloadResult d = fetch(body.size(), true);
    Check(d.status == S::kOk && update_tests::GetFile(dest) == body && d.bytes == body.size(),
          "curl download: a redirect followed by setup, the body to the file (" + d.error + ")");
    Check(s.urls.size() == 2 && s.urls[0] == start && s.urls[1] == hop && d.hosts.size() == 2 && d.hosts[1] == "release-assets.githubusercontent.com",
          "curl download: each address asked once, in order, as checked (no re-escaping)");
    Check(s.longs[curl::kOptFollowLocation] == 0 && s.longs[curl::kOptNoSignal] == 1 && s.longs[curl::kOptPathAsIs] == 1,
          "curl download: libcurl follows no redirect itself, no signals, the path as it is");
    Check(!s.header_lists.empty() && std::count(s.header_lists[1].begin(), s.header_lists[1].end(), std::string("Accept-Encoding: identity")) == 1 &&
              s.user_agents.size() == 2 && s.user_agents[1] == "FM4ever-Setup" && s.protocols.size() >= 2 && s.protocols[0] == "https",
          "curl download: User-Agent, no compression, https only");
    Check(s.cleanups == 2 && s.lists_freed == 2 && s.removes == 2 && s.added.empty(), "curl download: every handle and list released");
    fs::remove(dest, ec);
  }
  {
    // 6 MB in one go: curl is paused at the buffer's 4 MB and goes on once it is read.
    fake::State s;
    fake::g = &s;
    const std::string body = Pattern(6u << 20);
    s.replies[start] = fake::Ok(body);
    const DownloadResult d = fetch(body.size(), true);
    Check(d.status == S::kOk && update_tests::GetFile(dest) == body && s.pauses >= 1,
          "curl download: paused while the buffer is full, every byte in order (" + std::to_string(s.pauses) + " pauses)");
    fs::remove(dest, ec);
  }
  {
    fake::State s;
    fake::g = &s;
    fake::Reply r;
    r.headers = "HTTP/1.1 100 Continue\r\n\r\nHTTP/2 200 \r\ncontent-length: 3\r\netag: \"e\"\r\n\r\n";
    r.body = "abc";
    s.replies[start] = r;
    const DownloadResult d = fetch(10, false);
    Check(d.status == S::kOk && update_tests::GetFile(dest) == "abc", "curl download: an interim 100 reply skipped; HTTP/2's lower-case headers read");
    fs::remove(dest, ec);
  }
  {
    fake::State s;
    fake::g = &s;
    fake::Reply r;
    r.headers = "HTTP/2 404 \r\ncontent-length: 0\r\n\r\n";
    s.replies[start] = r;
    const DownloadResult d = fetch(10, false);
    Check(d.status == S::kHttpStatus && d.http_status == 404 && !fs::exists(dest, ec), "curl download: a 404 is an HTTP status, nothing written");
  }
  {
    fake::State s;
    fake::g = &s;
    fake::Reply r;
    r.result = curl::kCouldntResolveHost;
    s.replies[start] = r;
    const DownloadResult d = fetch(10, false);
    Check(d.status == S::kOffline && d.error.find("resolve") != std::string::npos, "curl download: no name lookup is offline (" + d.error + ")");
    r.result = curl::kPeerFailedVerification;
    s.replies[start] = r;
    Check(fetch(10, false).status == S::kCertificate, "curl download: a refused certificate is told apart");
  }
  {
    fake::State s;
    fake::g = &s;
    fake::Reply r = fake::Ok(Pattern(1000));
    r.body.resize(500);
    r.result = 56;  // CURLE_RECV_ERROR
    s.replies[start] = r;
    const DownloadResult d = fetch(1000, true);
    Check(d.status == S::kNetwork && !fs::exists(dest, ec) && !fs::exists(fs::path(dest) += ".part", ec),
          "curl download: a connection broken part-way: network, no file and no .part left (" + d.error + ")");
  }
  {
    fake::State s;
    fake::g = &s;
    fake::Reply r;
    r.hang = true;
    s.replies[start] = r;
    std::atomic<bool> cancel{false};
    std::thread stopper([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(80));
      cancel = true;
    });
    const auto t0 = std::chrono::steady_clock::now();
    const DownloadResult d = fetch(10, false, &cancel);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    stopper.join();
    Check(d.status == S::kCancelled && ms < 1000, "curl download: a cancel in a request that never answers returns in " + std::to_string(ms) + " ms");
    const auto t1 = std::chrono::steady_clock::now();
    const DownloadResult st = fetch(10, false, nullptr, 150);
    const auto ms2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    Check(st.status == S::kNetwork && ms2 >= 150 && ms2 < 2000 && st.error.find("stalled") != std::string::npos,
          "curl download: nothing for the stall time is a network failure (" + std::to_string(ms2) + " ms)");
  }
  {
    // Byte ranges, as GitHub's file host answers them.
    fake::State s;
    fake::g = &s;
    const std::string file = Pattern(100);
    std::unique_ptr<DownloadTransport> t = MakeCurlTransport(api);
    fake::Reply r302;
    r302.headers = "HTTP/1.1 302 Found\r\nLocation: " + hop + "\r\n\r\n";
    s.replies[start] = r302;
    fake::Reply part;
    part.headers = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 10-19/100\r\nContent-Length: 10\r\nETag: \"e1\"\r\n\r\n";
    part.body = file.substr(10, 10);
    s.replies[hop] = part;
    RangeReaderOptions o;
    o.url = start;
    o.total = 100;
    o.transport = t.get();
    HttpsRangeReader reader(o);
    std::string got;
    const auto sink = [&](const void* p, size_t n) {
      got.append(static_cast<const char*>(p), n);
      return true;
    };
    std::string why;
    Check(reader.Read(10, 10, sink, &why) == S::kOk && got == file.substr(10, 10) && s.ranges.size() == 2 && s.ranges[0] == "10-19" &&
              s.ranges[1] == "10-19",
          "curl range: Range sent through the redirect, the bytes asked for (" + why + ")");
    s.replies[hop].headers = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nETag: \"e1\"\r\n\r\n";
    s.replies[hop].body = file;
    Check(reader.Read(10, 10, sink, &why) == S::kNoRange, "curl range: a server that sends the whole file: the whole zip instead");
    s.replies[hop] = part;
    s.replies[hop].headers = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 10-19/100\r\nContent-Length: 10\r\nETag: \"e2\"\r\n\r\n";
    Check(reader.Read(10, 10, sink, &why) == S::kChanged, "curl range: another ETag: the file changed (" + why + ")");
  }
  fake::g = nullptr;
  fs::remove_all(base, ec);
}

// The release's Linux files beside Windows' (update_check.h ReleaseAssetNamesFor, FindReleaseAssets).
static void NameTests() {
  const ReleaseAssetNames w = ReleaseAssetNamesFor("0.7.1", ReleasePlatform::kWindows);
  const ReleaseAssetNames l = ReleaseAssetNamesFor("0.7.1", ReleasePlatform::kLinux);
  Check(w.zip == "FM4ever-0.7.1.zip" && w.list == "release.json" && w.signature == "release.json.sig", "linux update: Windows' names as since 0.4.12");
  Check(l.zip == "FM4ever-0.7.1-linux.zip" && l.list == "release-linux.json" && l.signature == "release-linux.json.sig", "linux update: Linux's names");
  const std::string d = "https://github.com/fm4ever-test/fm4ever/releases/download/v0.7.1/";
  std::string assets;
  for (const char* n : {"FM4ever-0.7.1.zip", "release.json", "release.json.sig", "FM4ever-0.7.1-linux.zip", "release-linux.json",
                        "release-linux.json.sig", "FM4ever-Setup-x86_64.AppImage", "SHA256SUMS"}) {
    assets += std::string(assets.empty() ? "" : ",") + "{\"name\":\"" + n + "\",\"browser_download_url\":\"" + d + n + "\",\"size\":10}";
  }
  const std::string reply = "{\"tag_name\":\"v0.7.1\",\"html_url\":\"https://github.com/fm4ever-test/fm4ever/releases/tag/v0.7.1\",\"assets\":[" +
                            assets + "]}";
  const std::string page = "https://github.com/fm4ever-test/fm4ever/releases";
  const UpdateCheckResult rl = EvaluateLatestRelease(reply, "0.7.0", page, "github.com/fm4ever-test/fm4ever", ReleasePlatform::kLinux);
  Check(rl.can_update && rl.assets.platform == ReleasePlatform::kLinux && rl.assets.zip.url == d + "FM4ever-0.7.1-linux.zip" &&
            rl.assets.list.name == "release-linux.json" && rl.assets.signature.name == "release-linux.json.sig",
        "linux update: a release with both platforms: Linux takes its own three (" + rl.no_update_why + ")");
  const UpdateCheckResult rw = EvaluateLatestRelease(reply, "0.7.0", page, "github.com/fm4ever-test/fm4ever", ReleasePlatform::kWindows);
  Check(rw.can_update && rw.assets.zip.url == d + "FM4ever-0.7.1.zip" && rw.assets.list.name == "release.json", "linux update: ... and Windows its own");
  const std::string windows_only = "{\"tag_name\":\"v0.7.1\",\"assets\":[{\"name\":\"FM4ever-0.7.1.zip\",\"browser_download_url\":\"" + d +
                                   "FM4ever-0.7.1.zip\",\"size\":10},{\"name\":\"release.json\",\"browser_download_url\":\"" + d +
                                   "release.json\",\"size\":10},{\"name\":\"release.json.sig\",\"browser_download_url\":\"" + d + "release.json.sig\",\"size\":10}]}";
  const UpdateCheckResult rn = EvaluateLatestRelease(windows_only, "0.7.0", page, "github.com/fm4ever-test/fm4ever", ReleasePlatform::kLinux);
  Check(rn.kind == UpdateCheckResult::Kind::kNewer && !rn.can_update && rn.no_update_why.find("linux") != std::string::npos,
        "linux update: a release without the Linux files: the notice, no Update now (" + rn.no_update_why + ")");
  for (const char* p : {"fm4_game.so", "FM4_GAME.SO", "fm4_XMediaFacade_default.so", "fm4_SpeechFacade_default.so", "bin/program-files.txt"}) {
    Check(!ReleasePathProblem(p).empty(), std::string("linux update: protected: ") + p);
  }
  for (const char* p : {"FM4ever", "FM4ever-Setup", "librexruntime.so", "librexgpu-xenos.so", "python/bin/python3", "convert/scripts/data/fm4native.so"}) {
    Check(ReleasePathProblem(p).empty(), std::string("linux update: not protected: ") + p);
  }
}

// The swap over a symbolic link (Python's bin/python3 -> python3.13), the
// AppImage copy's list after an update, the execute bits' rule, the restart's command line, the AppImage's refusals.
static void SwapTests(const fs::path& base) {
  using namespace update_tests;
  std::error_code ec;
  fs::remove_all(base, ec);
  const Key k = MakeKey(7);
  Spec s;
  s.version = "0.7.1";
  s.min_setup = "0.7.0";
  s.built_by = "";
  s.files = {{"LICENSE.md", "same licence"}, {"python/bin/python3", "the interpreter", "changed", -1, true}, {"zz/last.txt", "NEW last"}};
  const Made m = MakeRelease(base / "zips" / "FM4ever-0.7.1-linux.zip", s, k);
  const fs::path dir = base / "install";
  PutFile(dir / "LICENSE.md", "same licence");
  PutFile(dir / "python" / "bin" / "python3.13", "the interpreter");
  PutFile(dir / "zz" / "last.txt", "old last");
  fs::create_symlink("python3.13", dir / "python" / "bin" / "python3", ec);
  if (ec) {
    std::printf("      (the swap over a symbolic link: not run, this system won't make one here: %s)\n", ec.message().c_str());
  } else {
    ReleaseCheckInput in;
    in.zip = m.zip;
    in.outer_list = m.outer;
    in.outer_signature = m.outer_sig;
    in.key = k.pub;
    in.installed_version = "0.7.0";
    in.setup_version = "0.7.1";
    CheckedRelease rel;
    std::string why;
    Check(CheckReleaseZip(in, rel, &why), "linux swap: the release checks out (" + why + ")");
    UpdatePlan plan;
    UpdateControl c;
    c.rename_tries = 1;
    c.delete_tries = 1;
    Check(PlanUpdate(dir, rel, plan, c, &why), "linux swap: a link where the list has a file is planned, not refused (" + why + ")");
    const auto link_action = std::find_if(plan.actions.begin(), plan.actions.end(), [](const UpdateAction& a) { return a.path == "python/bin/python3"; });
    Check(link_action != plan.actions.end() && link_action->kind == UpdateAction::Kind::kReplace,
          "linux swap: the link is replaced (whatever it points at has the listed bytes)");
    UpdateLock lock;
    Check(lock.Acquire(dir, 0, &why), "linux swap: the lock (" + why + ")");
    // First the way back: the last file fails, the link comes back as a link.
    Check(StageUpdate(lock, dir, rel, "0.7.0", plan, c, &why), "linux swap: staged (" + why + ")");
    UpdateControl fail = c;
    fail.fault = [](std::string_view point, std::string_view path) { return point == "swap-to-new" && path.find("last.txt") != std::string_view::npos; };
    UpdateResult r = SwapUpdate(lock, dir, fail);
    Check(r.outcome == UpdateOutcome::kRolledBack && fs::is_symlink(fs::symlink_status(dir / "python" / "bin" / "python3", ec)) &&
              fs::read_symlink(dir / "python" / "bin" / "python3", ec) == "python3.13" && GetFile(dir / "zz" / "last.txt") == "old last",
          "linux swap: a failure part-way puts the link back as it was");
    Check(StageUpdate(lock, dir, rel, "0.7.0", plan, c, &why), "linux swap: staged again (" + why + ")");
    r = SwapUpdate(lock, dir, c);
    Check(r.outcome == UpdateOutcome::kNeedsFinish && fs::is_regular_file(fs::symlink_status(dir / "python" / "bin" / "python3", ec)) &&
              GetFile(dir / "python" / "bin" / "python3") == "the interpreter" && GetFile(dir / "zz" / "last.txt") == "NEW last",
          "linux swap: then the file in the link's place");
    r = FinishUpdate(lock, dir, c);
    Check(r.outcome == UpdateOutcome::kNeedsGameCode && !fs::exists(fs::symlink_status(dir / "python" / "bin" / "python3.fm4old", ec)),
          "linux swap: finishing removes the link that was set aside");
    lock.Release();
  }

  // The AppImage copy's list after an update, and the execute bits' rule.
  {
    const fs::path p = base / "settle";
    Spec t;
    t.files = {{"FM4ever", "game", "changed", -1, true}, {"LICENSE.md", "licence"}, {"gamebuild/bin/clang", "cc", "changed", -1, true}};
    for (const SpecFile& f : t.files) PutFile(p / PathFromUtf8(f.path), f.data);
    PutFile(p / "release.json", ListText(t, "", 0));
    PutFile(p / "bin" / "program-files.txt", "old/from-the-appimage.txt\n");
    std::string why;
    const bool ok = SettleProgramFiles(p, &why);
    Check(ok && GetFile(p / "bin" / "program-files.txt") == "FM4ever\nLICENSE.md\ngamebuild/bin/clang\nrelease.json\nrelease.json.sig\n",
          "linux settle: the AppImage copy's list becomes the release's files and its two lists (" + why + ")");
    fs::remove(p / "release.json", ec);
    Check(!SettleProgramFiles(p, &why), "linux settle: no list beside the program: nothing to settle (" + why + ")");
    using P = fs::perms;
    ReleaseFileEntry f;
    f.exec = true;
    Check(ProgramNeedsExecBit(f, true, P::owner_read | P::owner_write) && ProgramNeedsExecBit(f, true, P::owner_all) &&
              !ProgramNeedsExecBit(f, true, P::owner_all | P::group_read | P::group_exec | P::others_read | P::others_exec) &&
              !ProgramNeedsExecBit(f, false, P::none),
          "linux settle: exec files get every execute bit; a link or a folder is left");
    f.exec = false;
    Check(!ProgramNeedsExecBit(f, true, P::owner_read), "linux settle: a file the list doesn't mark exec is left");
#ifndef _WIN32
    t.files[0].exec = true;
    PutFile(p / "release.json", ListText(t, "", 0));
    fs::permissions(p / "FM4ever", P::owner_read | P::owner_write | P::group_read | P::others_read, fs::perm_options::replace, ec);
    SettleProgramFiles(p, &why);
    const P now = fs::status(p / "FM4ever", ec).permissions();
    Check((now & P::owner_exec) != P::none && (now & P::others_exec) != P::none && (fs::status(p / "LICENSE.md", ec).permissions() & P::owner_exec) == P::none,
          "linux settle: FM4ever runnable again, LICENSE.md not");
#endif
  }

  // The restart's command line, the same on both platforms.
  {
    const std::vector<std::string> a = FinishUpdateCommand(PathFromUtf8("/home/deck/FM4EVER"), 4800000, false, "");
    Check(a.size() == 3 && a[0] == PathToUtf8(PathFromUtf8("/home/deck/FM4EVER") / kSetupExeName) && a[1] == "--finish-update" &&
              a[2] == "--update-downloaded=4800000",
          "linux restart: the folder's setup, --finish-update, the download's size");
    const std::vector<std::string> b = FinishUpdateCommand(PathFromUtf8("/x"), 0, true, "/t/fm4.user.toml");
    Check(b.size() == 4 && b[2] == "--headless" && b[3] == "--user-config=/t/fm4.user.toml", "linux restart: headless, a test's settings file");
    Check(kUpdateRestartsInPlace ==
#ifdef _WIN32
              false,
#else
              true,
#endif
          "linux restart: Linux runs the new setup in this process's place, Windows starts it");
#ifdef _WIN32
    Check(!ExecInPlace({"C:\\x.exe"}).empty(), "linux restart: no exec in place on Windows");
#endif
  }

  // An AppImage older than the install, or one with an update to finish, doesn't copy itself in.
  {
    const fs::path i = base / "appimage";
    PutFile(i / kGameExeName, std::string("a game ") + FM4SETUP_GAME_INFO_PREFIX + "version=0.7.1;stamp=2; the rest");
    Check(!ProgramCopyRefusal(i, "0.7.0").empty() && ProgramCopyRefusal(i, "0.7.1").empty() && ProgramCopyRefusal(i, "0.8.0").empty(),
          "appimage: an older AppImage doesn't copy over a newer install; the same or newer does");
    PutFile(i / ".fm4update" / "journal.json", "{\"state\":\"swapping\",\"from\":\"0.7.0\",\"to\":\"0.7.1\",\"actions\":[]}");
    Check(!ProgramCopyRefusal(i, "0.8.0").empty(), "appimage: nor over an update that isn't finished");
    PutFile(i / ".fm4update" / "journal.json", "{");
    Check(ProgramCopyRefusal(i, "0.8.0").empty(), "appimage: a damaged journal doesn't stop it (the copy is the way out)");
    Check(ProgramCopyRefusal(base / "nothing-here", "0.7.0").empty(), "appimage: a new folder is copied into");
  }
  fs::remove_all(base, ec);
}

static void Run(const fs::path& scratch) {
  const fs::path base = scratch / "linux_update";
  std::error_code ec;
  fs::remove_all(base, ec);
  CurlDownloadTests(base / "curl");
  NameTests();
  SwapTests(base / "swap");
  fs::remove_all(base, ec);
}

}  // namespace linux_update_tests

// The shared budget and the pool (fm4setup/jobs.h): slots and memory held, first come first served, a job larger
// than the budget alone, the pool's results in list order whatever order the jobs end in, a stop.
static void JobTests() {
  using namespace std::chrono_literals;
  {
    JobBudget b(3, 1000);
    const bool three = b.TryAcquire(100) && b.TryAcquire(100) && b.TryAcquire(100);
    Check(three && !b.TryAcquire(1) && b.InUse() == 3, "jobs: a slot each, three at most");
    b.Release(100);
    b.Release(100);
    b.Release(100);
    Check(b.TryAcquire(600) && !b.TryAcquire(600) && b.TryAcquire(400), "jobs: memory counted");
    b.Release(600);
    b.Release(400);
    Check(b.TryAcquire(5000) && !b.TryAcquire(1), "jobs: a job larger than the budget, alone");
    b.Release(5000);
    // a waiting job goes before a later one that would fit
    Check(b.TryAcquire(900), "jobs: one held");
    std::atomic<bool> got{false};
    std::thread waiter([&] { got = b.Acquire(500); });
    std::this_thread::sleep_for(150ms);
    Check(!got && !b.TryAcquire(50), "jobs: a waiting job keeps the others out");
    b.Release(900);
    waiter.join();
    Check(got && b.InUse() == 1, "jobs: the waiting job got its turn");
    b.Release(500);
    std::atomic<bool> stop{true};
    Check(b.TryAcquire(1000) && !b.Acquire(10, &stop), "jobs: a stop ends the wait");
    b.Release(1000);
  }
  {
    JobBudget b(3, 1ull << 30);
    std::vector<PoolJob> jobs(20);
    std::atomic<int> now{0}, most{0};
    for (size_t i = 0; i < jobs.size(); ++i) {
      jobs[i].seconds = double(i % 4);
      jobs[i].memory = 1;
      jobs[i].run = [&, i](const std::function<void(const std::string&)>& line) {
        const int n = ++now;
        for (int m = most; n > m && !most.compare_exchange_weak(m, n);) {
        }
        line("job " + std::to_string(i) + " a");
        std::this_thread::sleep_for(std::chrono::milliseconds(5 + 7 * ((i * 7) % 5)));
        line("job " + std::to_string(i) + " b");
        --now;
        return int(i);
      };
    }
    std::vector<size_t> order;
    bool lines_ok = true;
    const std::vector<PoolResult> r = RunPool(jobs, b, 0, nullptr, [&](size_t i, const PoolResult& res) {
      order.push_back(i);
      lines_ok = lines_ok && res.ran && res.code == int(i) && res.lines.size() == 2 &&
                 res.lines[0] == "job " + std::to_string(i) + " a";
    });
    bool in_order = order.size() == jobs.size();
    for (size_t i = 0; in_order && i < order.size(); ++i) in_order = order[i] == i;
    Check(in_order && lines_ok && r.size() == jobs.size(), "jobs: the pool hands the results back in list order");
    Check(most >= 2 && most <= 3, "jobs: the pool runs " + std::to_string(most.load()) + " at once (3 slots)");
    // memory: two jobs of 600 in 1000 never at once
    JobBudget m(8, 1000);
    std::vector<PoolJob> big(4);
    now = 0;
    most = 0;
    for (PoolJob& j : big) {
      j.memory = 600;
      j.run = [&](const std::function<void(const std::string&)>&) {
        const int n = ++now;
        for (int mm = most; n > mm && !most.compare_exchange_weak(mm, n);) {
        }
        std::this_thread::sleep_for(20ms);
        --now;
        return 0;
      };
    }
    RunPool(big, m, 0, nullptr, {});
    Check(most == 1, "jobs: the memory budget keeps big jobs apart");
    // a stop: the jobs not started never run
    std::atomic<bool> stop{false};
    std::atomic<int> ran{0};
    std::vector<PoolJob> some(10);
    for (PoolJob& j : some) {
      j.memory = 1;
      j.run = [&](const std::function<void(const std::string&)>&) {
        ++ran;
        stop = true;
        std::this_thread::sleep_for(10ms);
        return 0;
      };
    }
    JobBudget one(1, 1000);
    size_t released = 0, not_run = 0;
    RunPool(some, one, 0, &stop, [&](size_t, const PoolResult& res) {
      ++released;
      not_run += res.ran ? 0 : 1;
    });
    Check(ran == 1 && released == some.size() && not_run == some.size() - 1, "jobs: after a stop no job starts");
  }
}

// The job-count rule (native/fm4jobs.c): every case of scripts\data\jobcount_cases.json, the table jobcount.py
// and the development scripts' job count are checked against too; and setup's own figures (GameBuildJobs' compiler, the 1 GB kept free).
static void JobRuleTests(const fs::path& repo) {
  const std::vector<uint8_t> raw = ReadAll(repo / "scripts" / "data" / "jobcount_cases.json");
  JsonValue cases;
  std::string err;
  const bool parsed = ParseJson(std::string(raw.begin(), raw.end()), cases, &err) && cases.Find("rows") &&
                      cases.Find("rows")->IsArray() && cases.Find("budget") && cases.Find("budget")->IsArray();
  Check(parsed, "job count: the table of cases read " + err);
  if (!parsed) return;
  size_t n = 0, wrong = 0;
  for (const JsonValue& r : cases.Find("rows")->array) {
    const JsonValue* avail = r.Find("avail");
    const uint64_t a = avail && avail->IsNumber() ? uint64_t(avail->number) : UINT64_MAX;
    const int got = fm4jobs_count(int(r.Num("cores")), a, uint64_t(r.Num("per_job")), uint64_t(r.Num("keep")),
                                  int(r.Num("limit")));
    ++n;
    if (got != int(r.Num("jobs"))) {
      ++wrong;
      Check(false, "job count: " + r.Str("kind") + ", " + std::to_string(int(r.Num("cores"))) + " cores: " +
                       std::to_string(got) + ", the table " + std::to_string(int(r.Num("jobs"))));
    }
    if (r.Str("kind").rfind("game code", 0) == 0) {
      wrong += uint64_t(r.Num("per_job")) != kCompileJobBytes || uint64_t(r.Num("keep")) != FM4JOBS_KEEP_BYTES;
    }
  }
  for (const JsonValue& b : cases.Find("budget")->array) {
    ++n;
    wrong += fm4jobs_budget_memory(uint64_t(b.Num("avail"))) != uint64_t(b.Num("memory"));
  }
  Check(n > 40 && wrong == 0, "job count: " + std::to_string(n) + " cases of the table, " + std::to_string(wrong) +
                                  " wrong");
  const int cores = std::max(1, int(std::thread::hardware_concurrency()));
  Check(InstallJobs(3) == 3 && InstallJobs() == cores && GameBuildJobs() >= 1 && GameBuildJobs() <= cores &&
            InstallJobMemory() >= (512ull << 20),
        "job count: this PC: " + std::to_string(InstallJobs()) + " install slots, " + std::to_string(GameBuildJobs()) +
            " compilers");
}

// ---- Linux desktop integration: Steam's shortcuts.vdf, the menu entries, the AppImage's copy ----

static std::vector<uint8_t> Bytes(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

// A shortcuts.vdf as Steam writes it, with one shortcut the player added by hand (a random appid, played, in a
// collection) and values of every fixed-size type, so a round trip has to keep them all.
static std::string PlayersShortcutsVdf() {
  auto str = [](const std::string& k, const std::string& v) { return std::string("\x01") + k + '\0' + v + '\0'; };
  auto i32 = [](const std::string& k, uint32_t v) {
    std::string s = std::string("\x02") + k + '\0';
    for (int i = 0; i < 4; ++i) s += char((v >> (8 * i)) & 0xFF);
    return s;
  };
  std::string e;
  e += i32("appid", 0xD1A2B3C4u);
  e += str("AppName", "FM4ever");
  e += str("Exe", "\"/home/deck/FM4ever/FM4ever\"");
  e += str("StartDir", "\"/home/deck/FM4ever/\"");
  e += str("icon", "");
  e += str("ShortcutPath", "");
  e += str("LaunchOptions", "");
  e += i32("IsHidden", 0);
  e += i32("AllowDesktopConfig", 1);
  e += i32("AllowOverlay", 1);
  e += i32("OpenVR", 0);
  e += i32("Devkit", 0);
  e += str("DevkitGameID", "");
  e += i32("DevkitOverrideAppID", 0);
  e += i32("LastPlayTime", 1762900000u);
  e += std::string("\x03") + "Volume" + '\0' + std::string("\x00\x00\x80\x3F", 4);       // a float
  e += std::string("\x07") + "Big" + '\0' + std::string("\x01\x02\x03\x04\x05\x06\x07\x08", 8);  // a uint64
  e += str("FlatpakAppID", "");
  e += std::string(1, '\0') + "tags" + '\0' + str("0", "Racing") + "\x08";
  std::string other = i32("appid", 0x80001234u) + str("AppName", "Some Emulator") + str("Exe", "\"/usr/bin/emu\"") +
                      std::string(1, '\0') + "tags" + '\0' + "\x08";
  return std::string(1, '\0') + "shortcuts" + '\0' + std::string(1, '\0') + "0" + '\0' + e + "\x08" +
         std::string(1, '\0') + "1" + '\0' + other + "\x08" + "\x08" + "\x08";
}

// A path in shortcuts.vdf as this system's Steam writes it (Windows: backslashes; the tests' Linux paths kept on
// Linux).
static std::string SteamForm(std::string s) {
#ifdef _WIN32
  std::replace(s.begin(), s.end(), '/', '\\');
#endif
  return s;
}
// StartDir as this system's Steam writes it, in quotes (Windows: with the folder's last backslash).
static std::string SteamFolderForm(const std::string& folder) {
#ifdef _WIN32
  return "\"" + SteamForm(folder) + "\\\"";
#else
  return "\"" + folder + "\"";
#endif
}

static void LinuxDesktopTests(const fs::path& scratch) {
  // CRC-32's check value, and the appid rule.
  Check(Crc32("123456789", 9) == 0xCBF43926u, "steam: CRC-32 check value");
  Check((ShortcutAppId("\"/a/FM4ever\"", "FM4ever") & 0x80000000u) != 0, "steam: a shortcut's appid has its top bit");

  // The player's file read and written back unchanged.
  const std::string original = PlayersShortcutsVdf();
  VdfNode vdf;
  std::string err;
  const bool parsed = ParseBinaryVdf(Bytes(original), &vdf, &err);
  Check(parsed && WriteBinaryVdf(vdf) == Bytes(original), "steam vdf: the player's file round-trips byte for byte " + err);
  Check(ShortcutCount(vdf) == 2 && ShortcutEntry(vdf, 0)->Str("exe") == "\"/home/deck/FM4ever/FM4ever\"" &&
            ShortcutEntry(vdf, 0)->U32("appid") == 0xD1A2B3C4u && ShortcutEntryAppId(*ShortcutEntry(vdf, 0)) == 0xD1A2B3C4u,
        "steam vdf: its entries read (keys matched without case)");

  // Adding: everything before the shortcuts' end stays, the new entry follows, then the two ends.
  ShortcutSpec spec;
  spec.exe = PathFromUtf8("/home/deck/.local/share/FM4ever/program/FM4ever");
  spec.start_dir = PathFromUtf8("/home/deck/.local/share/FM4ever/program");
  spec.icon = PathFromUtf8("/home/deck/.local/share/FM4ever/program/art/linux/fm4ever.png");
  VdfNode added = vdf;
  const uint32_t appid = AddShortcut(added, spec);
  const std::vector<uint8_t> out = WriteBinaryVdf(added);
  const std::vector<uint8_t> orig = Bytes(original);
  const bool prefix = out.size() > orig.size() && std::equal(orig.begin(), orig.end() - 2, out.begin()) &&
                      out[out.size() - 1] == 0x08 && out[out.size() - 2] == 0x08;
  VdfNode back;
  const bool reread = ParseBinaryVdf(out, &back, &err);
  const VdfNode* ours = reread ? ShortcutEntry(back, 2) : nullptr;
  Check(prefix && ours && ours->key == "2" && ours->Str("AppName") == "FM4ever" &&
            ours->Str("Exe") == SteamForm("\"/home/deck/.local/share/FM4ever/program/FM4ever\"") &&
            ours->Str("StartDir") == SteamFolderForm("/home/deck/.local/share/FM4ever/program") &&
            ours->U32("appid") == appid && appid == ShortcutAppId(ours->Str("Exe"), "FM4ever") &&
            ours->U32("AllowOverlay") == 1 && ours->Child("tags") && ours->Child("tags")->type == VdfType::kMap,
        "steam vdf: a shortcut added after the others, the rest of the file byte for byte");
  // Removed again: the player's file as it was.
  ShortcutMatch m = MatchShortcuts(added, spec.start_dir, "FM4ever", [](const fs::path&) { return true; });
  VdfNode removed = added;
  RemoveShortcuts(removed, m.into_install);
  Check(m.into_install.size() == 1 && m.into_install[0] == 2 && WriteBinaryVdf(removed) == orig,
        "steam vdf: setup's shortcut found by its folder and removed, the file as it was");

  // The hand-made shortcut: into ~/FM4ever (already there), or pointing at a deleted install (pointed again).
  m = MatchShortcuts(vdf, PathFromUtf8("/home/deck/FM4ever"), "FM4ever", [](const fs::path&) { return true; });
  Check(m.into_install.size() == 1 && m.into_install[0] == 0 && m.dead_named.empty(),
        "steam: the player's own shortcut into the install counts as FM4ever in Steam");
  m = MatchShortcuts(vdf, spec.start_dir, "FM4ever", [](const fs::path&) { return false; });
  VdfNode retarget = vdf;
  const uint32_t kept = m.dead_named.size() == 1 ? RetargetShortcut(retarget, m.dead_named[0], spec) : 0;
  const VdfNode* r = ShortcutEntry(retarget, 0);
  Check(m.into_install.empty() && kept == 0xD1A2B3C4u && r->Str("Exe") == SteamForm("\"" + PathToUtf8(spec.exe) + "\"") &&
            r->U32("LastPlayTime") == 1762900000u && r->Str("icon") == SteamForm(PathToUtf8(spec.icon)) &&
            ShortcutEntry(retarget, 1)->Str("AppName") == "Some Emulator",
        "steam: a shortcut named FM4ever to a deleted install is pointed at this one, its appid and play time kept");

  // A new user's empty file, and files that aren't read: never written over.
  VdfNode empty;
  Check(ParseBinaryVdf({}, &empty, &err) && AddShortcut(empty, spec) && ParseBinaryVdf(WriteBinaryVdf(empty), &back, &err) &&
            ShortcutCount(back) == 1 && ShortcutEntry(back, 0)->key == "0",
        "steam vdf: no file yet: the shortcuts map made with one entry");
  std::vector<uint8_t> cut(orig.begin(), orig.begin() + 40);
  VdfNode junk;
  Check(!ParseBinaryVdf(cut, &junk, &err) && !ParseBinaryVdf(Bytes(std::string("\x00shortcuts\x00\x09x\x00", 13)), &junk, &err),
        "steam vdf: a cut-short file and an unknown type are refused (" + err + ")");
  err.clear();

  // loginusers.vdf: the user who signed in last.
  const std::string users =
      "\"users\"\n{\n\t\"76561198000000001\"\n\t{\n\t\t\"AccountName\"\t\t\"a\"\n\t\t\"MostRecent\"\t\t\"0\"\n"
      "\t\t\"Timestamp\"\t\t\"1700000000\"\n\t}\n\t\"76561198000000777\"\n\t{\n\t\t\"AccountName\"\t\t\"b \\\"q\\\"\"\n"
      "\t\t\"MostRecent\"\t\t\"1\"\n\t\t\"Timestamp\"\t\t\"1600000000\"\n\t}\n}\n";
  Check(MostRecentSteamAccount(users) == uint32_t(76561198000000777ull - 76561197960265728ull) &&
            MostRecentSteamAccount("\"users\"\n{\n}\n") == 0,
        "steam: loginusers.vdf's most recent user as the userdata folder's account id");

  // Game Mode's artwork: the files the package has, never over the player's own.
  const fs::path base = scratch / "linux_desktop";
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base / "art" / "steam", ec);
  fs::create_directories(base / "grid", ec);
  std::ofstream(base / "art" / "steam" / "portrait.png", std::ios::binary) << "p";
  std::ofstream(base / "art" / "steam" / "hero.png", std::ios::binary) << "h";
  std::ofstream(base / "grid" / (std::to_string(appid) + "_hero.png"), std::ios::binary) << "players";
  const std::vector<GridCopy> grid = GridArtPlan(base / "art" / "steam", base / "grid", appid);
  Check(grid.size() == 1 && grid[0].to.filename() == std::to_string(appid) + "p.png",
        "steam: the artwork there is copied by appid, the player's own kept");

  // The menu entries.
  const std::string game = GameDesktopEntry(PathFromUtf8("/home/deck/.local/share/FM4ever/program"));
  // (the folder joined to the program's name as this system joins them: on Linux /home/deck/.../program/FM4ever)
  const fs::path prog_dir = PathFromUtf8("/home/deck/.local/share/FM4ever/program");
  Check(game ==
            "[Desktop Entry]\nType=Application\nVersion=1.5\nName=FM4ever\n"
            "Exec=" + DesktopExecArg(PathToUtf8(prog_dir / kGameExeName)) + "\n"
            "Path=" + DesktopString(PathToUtf8(prog_dir.lexically_normal())) + "\nIcon=fm4ever\nTerminal=false\nCategories=Game;\n"
            "StartupWMClass=FM4ever\nActions=setup;\n\n[Desktop Action setup]\nName=Open setup\n"
            "Exec=" + DesktopExecArg(PathToUtf8(prog_dir / kSetupExeName)) + "\n" &&
            DesktopExecArg("/home/deck/.local/share/FM4ever/program/FM4ever") ==
                "\"/home/deck/.local/share/FM4ever/program/FM4ever\"",
        "menu: FM4ever's entry");
  Check(SetupDesktopEntry(PathFromUtf8("/x")).find("Name=FM4ever Setup\n") != std::string::npos &&
            SetupDesktopEntry(PathFromUtf8("/x")).find("StartupWMClass=FM4ever-Setup\n") != std::string::npos,
        "menu: FM4ever Setup's entry");
  Check(DesktopExecArg("/a b/$x\"y\\z%") == "\"/a b/\\\\$x\\\\\"y\\\\\\\\z%%\"" && DesktopExecArg("/a\nb").empty() &&
            DesktopString("C:\\x") == "C:\\\\x" && DesktopUnescape("a\\\\b\\sc") == "a\\b c",
        "menu: Exec quoting (four backslashes for one), % doubled, line breaks refused");
  const fs::path data_home = base / "share";
  const fs::path odd_dir = base / "My $Games \"x\"";
  std::ofstream(base / "icon.png", std::ios::binary) << "png";
  Check(WriteMenuEntries(odd_dir, base / "icon.png", data_home, &err) &&
            DesktopEntryFolder(MenuEntryPaths(data_home).game) == odd_dir.lexically_normal() &&
            MenuEntriesFor(odd_dir, data_home).size() == 3 && MenuEntriesFor(base / "other", data_home).empty() &&
            fs::is_regular_file(MenuEntryPaths(data_home).icon, ec),
        "menu: written, read back to its folder, and only that folder's for Uninstall " + err);
  // Icon= names the icon file by its full path (a running desktop shell loads it at once); with no
  // fm4ever-setup.png beside the game's icon, setup's entry shows the game's.
  auto read_all = [](const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  const MenuEntryFiles mf = MenuEntryPaths(data_home);
  const std::string icon_line = "\nIcon=" + DesktopString(PathToUtf8(mf.icon.lexically_normal())) + "\n";
  Check(read_all(mf.game).find(icon_line) != std::string::npos && read_all(mf.setup).find(icon_line) != std::string::npos,
        "menu: Icon= the icon's full path; setup's entry the game's icon without its own");
  // Setup's own black-on-white icon beside the game's: its entry names that one, and Uninstall removes it too.
  std::ofstream(base / "fm4ever-setup.png", std::ios::binary) << "png2";
  const std::string setup_line = "\nIcon=" + DesktopString(PathToUtf8(mf.setup_icon.lexically_normal())) + "\n";
  Check(WriteMenuEntries(odd_dir, base / "icon.png", data_home, &err) && read_all(mf.setup).find(setup_line) != std::string::npos &&
            read_all(mf.game).find(icon_line) != std::string::npos && read_all(mf.setup_icon) == "png2" &&
            MenuEntriesFor(odd_dir, data_home).size() == 4,
        "menu: setup's entry names its own icon, the game's keeps the game's, both removed by Uninstall " + err);

  // The AppImage's copy: a first copy, nothing to do again, a changed file, a file the new version dropped.
  const fs::path image = base / "image", install = base / "install";
  fs::create_directories(image / "bin", ec);
  fs::create_directories(image / "python" / "lib" / "empty", ec);
  std::ofstream(image / kGameExeName, std::ios::binary) << "game";
  std::ofstream(image / kSetupExeName, std::ios::binary) << "setup";
  std::ofstream(image / "bin" / "inventory.json", std::ios::binary) << "{}";
  std::ofstream(image / "old.txt", std::ios::binary) << "dropped later";
  std::ofstream(image / "AppRun", std::ios::binary) << "the AppImage's own";
  // A link, as Python's bin/python3 -> python3.13 (Linux; Windows makes one only with a privilege: then left out).
  std::ofstream(image / "python" / "python3.13", std::ios::binary) << "py";
  fs::create_symlink("python3.13", image / "python" / "python3", ec);
  const bool links = !ec;
  ec.clear();
  ProgramCopyPlan plan;
  bool ok = PlanProgramCopy(image, install, &plan, &err) && plan.copy.size() == (links ? 6u : 5u) &&
            plan.remove.empty() && CopyProgram(image, install, plan, nullptr, nullptr, &err) &&
            (!links || (std::count(plan.all.begin(), plan.all.end(), std::string("python/python3")) == 1 &&
                        fs::is_symlink(fs::symlink_status(install / "python" / "python3", ec)) &&
                        fs::read_symlink(install / "python" / "python3", ec) == "python3.13"));
  ProgramCopyPlan again;
  ok = ok && PlanProgramCopy(image, install, &again, &err) && again.UpToDate() && !fs::exists(install / "AppRun", ec) &&
       fs::is_directory(install / "python" / "lib" / "empty", ec) && LooksLikeInstall(install);
  Check(ok, "appimage: the program copied (not the AppImage's own files), then up to date " + err);
  std::ofstream(image / "bin" / "inventory.json", std::ios::binary) << "{\"v\": 2}";
  fs::remove(image / "old.txt", ec);
  std::ofstream(install / "fm4.user.toml", std::ios::binary) << "the player's";
  ok = PlanProgramCopy(image, install, &again, &err) && again.copy == std::vector<std::string>{"bin/inventory.json"} &&
       again.remove == std::vector<std::string>{"old.txt"} && CopyProgram(image, install, again, nullptr, nullptr, &err);
  Check(ok && !fs::exists(install / "old.txt", ec) && fs::exists(install / "fm4.user.toml", ec) &&
            ReadAll(install / "bin" / "inventory.json").size() == 8 &&
            fs::is_regular_file(install / "bin" / kProgramListName, ec),
        "appimage: a newer image: the changed file copied, the dropped one removed, the player's files kept " + err);
  // A rebuilt image stamps every file anew: the same bytes are only given the new time, never copied.
  fs::last_write_time(image / kGameExeName, fs::last_write_time(image / kGameExeName, ec) + std::chrono::hours(1), ec);
  ProgramCopyPlan quick, full;
  ok = PlanProgramCopy(image, install, &quick, &err, false) && quick.copy == std::vector<std::string>{kGameExeName} &&
       PlanProgramCopy(image, install, &full, &err) && full.copy.empty() &&
       full.touch == std::vector<std::string>{kGameExeName} && CopyProgram(image, install, full, nullptr, nullptr, &err) &&
       PlanProgramCopy(image, install, &again, &err, false) && again.UpToDate();
  Check(ok, "appimage: a file with the same bytes and a new time: its time set, not copied " + err);

  // Where a later AppImage looks: the menu entry's install, then the normal folder, then ~/FM4ever.
  const fs::path home = base / "home", dh = home / ".local" / "share";
  for (const fs::path& d : {home / "FM4ever", dh / "FM4ever" / "program"}) {
    fs::create_directories(d, ec);
    std::ofstream(d / kGameExeName, std::ios::binary) << "g";
    std::ofstream(d / kSetupExeName, std::ios::binary) << "s";
  }
  std::vector<fs::path> found = FindInstalls(home / "Downloads" / "FM4ever-Setup-x86_64.AppImage", home, dh);
  const bool order1 = found.size() == 2 && found[0] == (dh / "FM4ever" / "program").lexically_normal() &&
                      found[1] == (home / "FM4ever").lexically_normal();
  WriteMenuEntries(home / "FM4ever", {}, dh, &err);
  found = FindInstalls(home / "Downloads" / "FM4ever-Setup-x86_64.AppImage", home, dh);
  Check(order1 && found.size() == 2 && found[0] == (home / "FM4ever").lexically_normal(),
        "appimage: installs found once each, the menu's first");
  Check(PortableTarget(base / "nothing-here") == base / "nothing-here" && PortableTarget(home) == home / "FM4ever" &&
            PortableTarget(home / "FM4ever") == home / "FM4ever",
        "appimage: a portable folder picked: itself when empty or an install, else FM4ever in it");

  // Uninstall of a normal AppImage install: the program folder inside the data folder is planned once, as the
  // program, not as "Other game data".
  Layout lay;
  lay.exe_dir = base / "data" / "program";
  lay.paths.portable = false;
  lay.paths.data_root = base / "data";
  lay.paths.game = lay.exe_dir / "game";
  lay.paths.update = lay.exe_dir / "update";
  lay.paths.user = lay.paths.data_root / "user";
  lay.paths.cache = lay.paths.data_root / "cache";
  lay.paths.logs = lay.paths.data_root / "logs";
  lay.paths.dlss = lay.paths.data_root / "dlss";
  fs::create_directories(lay.paths.game, ec);
  fs::create_directories(lay.paths.user / "fm4_installed", ec);
  fs::create_directories(lay.paths.cache, ec);
  std::ofstream(lay.exe_dir / kGameExeName, std::ios::binary) << "g";
  std::ofstream(lay.paths.game / "default.xex", std::ios::binary) << "x";
  std::ofstream(lay.paths.cache / "c", std::ios::binary) << "c";
  const UninstallPlan up = PlanUninstall(lay);
  bool program_as_other = false, has_game = false, has_prog = false;
  for (const UninstallPart& p : up.remove) {
    if (p.what == "Other game data" && p.path == lay.exe_dir) program_as_other = true;
    if (p.what == "Game (Disc 1)") has_game = true;
    if (p.what == "FM4ever's programs") has_prog = true;
  }
  Check(!program_as_other && has_game && has_prog && PathInside(lay.exe_dir, lay.paths.data_root) &&
            !PathInside(lay.paths.data_root, lay.exe_dir),
        "uninstall: a program folder inside the data folder is the program, not other data");
  fs::remove_all(base, ec);
}

// ---- crafted packages: a tiny STFS package made here (read-only form, one hash table, under 170 blocks) ----

struct StfsIn {
  std::string name;
  bool dir = false;
  uint16_t parent = 0xFFFF;
  std::vector<uint8_t> data;
  bool chained = false;  // its blocks listed through the hash table's next fields, not as one run
};

// The file table in data block 0, then each file's blocks. loop_file: that (chained) file's first block names
// itself as the next.
static std::vector<uint8_t> MakeStfs(const std::vector<StfsIn>& files, uint32_t content_type, uint64_t xuid = 0,
                                     int loop_file = -1) {
  constexpr size_t kB = 0x1000;
  std::vector<std::vector<uint8_t>> blocks(1, std::vector<uint8_t>(kB, 0));
  std::vector<uint32_t> next(1, 0xFFFFFF);
  std::vector<uint32_t> start(files.size(), 0);
  for (size_t f = 0; f < files.size(); ++f) {
    if (files[f].data.empty()) continue;
    start[f] = uint32_t(blocks.size());
    for (size_t at = 0; at < files[f].data.size(); at += kB) {
      std::vector<uint8_t> b(kB, 0);
      std::memcpy(b.data(), files[f].data.data() + at, std::min(kB, files[f].data.size() - at));
      next.push_back(at + kB < files[f].data.size() ? uint32_t(blocks.size() + 1) : 0xFFFFFF);
      blocks.push_back(std::move(b));
    }
    if (int(f) == loop_file) next[start[f]] = start[f];
  }
  auto be = [](uint8_t* p, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) p[i] = uint8_t(v >> (8 * (n - 1 - i)));
  };
  auto le = [](uint8_t* p, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) p[i] = uint8_t(v >> (8 * i));
  };
  for (size_t f = 0; f < files.size(); ++f) {
    uint8_t* e = blocks[0].data() + f * 0x40;
    const StfsIn& in = files[f];
    std::memcpy(e, in.name.data(), std::min<size_t>(in.name.size(), 0x28));
    const uint32_t count = uint32_t((in.data.size() + kB - 1) / kB);
    e[0x28] = uint8_t((in.name.size() & 0x3F) | (in.dir ? 0x80 : 0) | (in.dir || in.chained ? 0 : 0x40));
    le(e + 0x29, count, 3);
    le(e + 0x2C, count, 3);
    le(e + 0x2F, start[f], 3);
    be(e + 0x32, in.parent, 2);
    be(e + 0x34, in.dir ? 0 : in.data.size(), 4);
  }
  const size_t n = blocks.size();
  std::vector<uint8_t> out(0x1000 + kB + n * kB, 0);
  std::memcpy(out.data(), "CON ", 4);
  be(&out[0x340], 0x1000, 4);  // header size: the data from 0x1000
  be(&out[0x344], content_type, 4);
  be(&out[0x360], kTitleFm4, 4);
  be(&out[0x371], xuid, 8);
  out[0x379] = 0x24;
  out[0x37B] = 1;               // read-only form: one copy of each hash table
  le(&out[0x37C], 1, 2);        // the file table: one block, block 0
  be(&out[0x379 + 0x1C], n, 4);
  for (size_t i = 0; i < n; ++i) {
    const Sha1Digest d = Sha1::Of(blocks[i].data(), kB);
    uint8_t* h = &out[0x1000 + i * 0x18];
    std::memcpy(h, d.data(), 20);
    h[0x14] = 0x80;
    be(h + 0x15, next[i], 3);
    std::memcpy(&out[0x2000 + i * kB], blocks[i].data(), kB);
  }
  return out;
}

// ---- Add to Steam on Windows: Windows paths in shortcuts.vdf, the Steam folder, and the whole step on a
// made-up Steam folder in scratch, with stand-ins for Steam's program (no test ever looks at or closes a real Steam) ----

static std::string VdfStr(const std::string& k, const std::string& v) { return std::string("\x01") + k + '\0' + v + '\0'; }
static std::string VdfI32(const std::string& k, uint32_t v) {
  std::string s = std::string("\x02") + k + '\0';
  for (int i = 0; i < 4; ++i) s += char((v >> (8 * i)) & 0xFF);
  return s;
}
// A shortcut entry as Steam on Windows writes one ("Add a Non-Steam Game", seen in a real file: quoted Exe, StartDir
// with its last backslash, no icon: Steam shows the exe's own).
static std::string WindowsShortcutEntry(const std::string& key, uint32_t appid, const std::string& name,
                                        const std::string& exe, const std::string& dir, uint32_t played) {
  return std::string(1, '\0') + key + '\0' + VdfI32("appid", appid) + VdfStr("AppName", name) +
         VdfStr("Exe", "\"" + exe + "\"") + VdfStr("StartDir", "\"" + dir + "\"") + VdfStr("icon", "") +
         VdfStr("ShortcutPath", "") + VdfStr("LaunchOptions", "") + VdfI32("IsHidden", 0) +
         VdfI32("AllowDesktopConfig", 1) + VdfI32("AllowOverlay", 1) + VdfI32("OpenVR", 0) + VdfI32("Devkit", 0) +
         VdfStr("DevkitGameID", "") + VdfI32("DevkitOverrideAppID", 0) + VdfI32("LastPlayTime", played) +
         VdfStr("FlatpakAppID", "") + std::string(1, '\0') + "tags" + '\0' + VdfStr("0", "Emulators") + "\x08" + "\x08";
}
static std::string WindowsShortcutsVdf(const std::string& entries) {
  return std::string(1, '\0') + "shortcuts" + '\0' + entries + "\x08" + "\x08";
}

static void SteamWindowsTests(const fs::path& scratch) {
  std::string err;
  // The appid of a Windows path: CRC-32 of its UTF-8 bytes, quotes and backslashes included (the values from Python's
  // zlib.crc32, top bit set).
  Check(ShortcutAppId("\"C:\\Games\\FM4ever\\FM4ever.exe\"", "FM4ever") == 0x8F4360D5u &&
            ShortcutAppId("\"D:\\Spiele\\M\xC3\xBCller FM4ever\\FM4ever.exe\"", "FM4ever") == 0xFCDB3794u,
        "steam (Windows paths): the appid from the quoted path's UTF-8 bytes");

  // A file Steam on Windows wrote: read and written back byte for byte, its Windows paths as they were.
  const std::string emu = WindowsShortcutEntry("0", 0x8ABCDEF1u, "Some Emulator",
                                               "C:\\Program Files (x86)\\Emu\\emu.exe", "C:\\Program Files (x86)\\Emu\\",
                                               1762900000u);
  const std::string hand = WindowsShortcutEntry("1", 0x81234567u, "FM4ever", "c:\\games\\fm4ever\\FM4ever.exe",
                                                "c:\\games\\fm4ever\\", 1763000000u);
  const std::vector<uint8_t> win_file = Bytes(WindowsShortcutsVdf(emu + hand));
  VdfNode vdf;
  Check(ParseBinaryVdf(win_file, &vdf, &err) && WriteBinaryVdf(vdf) == win_file && ShortcutCount(vdf) == 2 &&
            ShortcutEntry(vdf, 0)->Str("exe") == "\"C:\\Program Files (x86)\\Emu\\emu.exe\"" &&
            SteamUnquoted(ShortcutEntry(vdf, 0)->Str("StartDir")) == PathFromUtf8("C:\\Program Files (x86)\\Emu\\"),
        "steam vdf (Windows paths): round trip byte for byte, the paths read " + err);

#ifdef _WIN32
  // Steam's path form: backslashes, no \\?\ prefix; FM4ever's shortcut for a program folder, the art beside it.
  Check(SteamQuoted(fs::path(L"C:/Games/FM4ever/FM4ever.exe")) == "\"C:\\Games\\FM4ever\\FM4ever.exe\"" &&
            SteamQuoted(fs::path(L"\\\\?\\C:\\Games\\FM4ever\\FM4ever.exe")) == "\"C:\\Games\\FM4ever\\FM4ever.exe\"",
        "steam (Windows): Exe as Steam writes it, backslashes, no long-path prefix");
  const fs::path win_prog = fs::path(L"C:\\Games\\FM4ever");
  const ShortcutSpec ws = FM4everShortcut(win_prog);
  Check(ws.exe == win_prog / "FM4ever.exe" && ws.start_dir == win_prog && ws.icon == ws.exe &&
            SteamArtFolder(win_prog) == win_prog / "art" / "steam",
        "steam (Windows): FM4ever.exe, its folder, its own icon; the pictures in art\\steam");
  // Added after the player's entries: everything before it kept, its fields in Windows form, the appid Steam's rule.
  {
    VdfNode emu_only;
    const std::vector<uint8_t> one = Bytes(WindowsShortcutsVdf(emu));
    ParseBinaryVdf(one, &emu_only, &err);
    const uint32_t id = AddShortcut(emu_only, ws);
    const std::vector<uint8_t> out = WriteBinaryVdf(emu_only);
    VdfNode back;
    const bool reread = ParseBinaryVdf(out, &back, &err);
    const VdfNode* e = reread ? ShortcutEntry(back, 1) : nullptr;
    Check(id == 0x8F4360D5u && e && e->key == "1" && e->U32("appid") == id &&
              e->Str("Exe") == "\"C:\\Games\\FM4ever\\FM4ever.exe\"" && e->Str("StartDir") == "\"C:\\Games\\FM4ever\\\"" &&
              e->Str("icon") == "C:\\Games\\FM4ever\\FM4ever.exe" && e->Str("AppName") == "FM4ever" &&
              std::equal(one.begin(), one.end() - 2, out.begin()),
          "steam vdf (Windows): FM4ever's entry in Windows form after the player's, the rest of the file kept " + err);
  }
  // Windows file names ignore case: the hand-made entry into c:\games\fm4ever is this install's; a neighbour isn't.
  ShortcutMatch m = MatchShortcuts(vdf, win_prog, "FM4ever", [](const fs::path&) { return true; });
  const ShortcutMatch other =
      MatchShortcuts(vdf, fs::path(L"C:\\Games\\FM4ever2"), "FM4ever", [](const fs::path&) { return true; });
  Check(m.into_install == std::vector<size_t>{1} && other.into_install.empty() && other.dead_named.empty(),
        "steam (Windows): a shortcut into the install found whatever its case; another folder's isn't");
  m = MatchShortcuts(vdf, fs::path(L"D:\\FM4ever"), "FM4ever", [](const fs::path&) { return false; });
  Check(m.into_install.empty() && m.dead_named == std::vector<size_t>{1},
        "steam (Windows): FM4ever's shortcut to a deleted install is pointed at the new one");
#endif

  // The whole step on a made-up Steam folder: Windows, the folder itself (home = that folder); Linux, under a made-up
  // home. Steam's program is the stand-ins below: "running" as the test says, closing and starting counted.
  const fs::path base = scratch / "fake-steam";
  std::error_code ec;
  fs::remove_all(base, ec);
#ifdef _WIN32
  const fs::path home = base;
  const fs::path root = base;
#else
  const fs::path home = base;
  const fs::path root = base / ".steam" / "steam";
#endif
  const fs::path prog = scratch / "fake-steam-program";
  fs::remove_all(prog, ec);
  fs::create_directories(root / "config", ec);
  fs::create_directories(SteamArtFolder(prog), ec);
  std::ofstream(prog / kGameExeName, std::ios::binary) << "game";
  for (const char* n : {"portrait", "wide", "hero", "logo"}) {
    std::ofstream(SteamArtFolder(prog) / (std::string(n) + ".png"), std::ios::binary) << n;
  }
  bool running = false;
  int closes = 0, starts = 0;
  bool close_works = true;
  std::vector<uint8_t> on_exit;  // what "Steam" writes to the file as it exits (empty: nothing)
  fs::path file;
  SetSteamProcessHooksForTests({[&] { return running; },
                                [&](const fs::path& r, std::string* detail) {
                                  ++closes;
                                  if (r != root || !close_works) {
                                    *detail = "the stand-in didn't close";
                                    return false;
                                  }
                                  if (!on_exit.empty()) {
                                    std::ofstream(file, std::ios::binary | std::ios::trunc)
                                        .write(reinterpret_cast<const char*>(on_exit.data()), std::streamsize(on_exit.size()));
                                  }
                                  running = false;
                                  return true;
                                },
                                [&](const fs::path& r) {
                                  if (r == root) ++starts;
                                  running = true;
                                }});
  std::ofstream(root / "config" / "loginusers.vdf", std::ios::binary) << "\"users\"\n{\n}\n";
  SteamResult::Kind why = SteamResult::Kind::kAdded;
  Check(FindSteamRoot(home) == root && SteamShortcutsFile(home, &why).empty() && why == SteamResult::Kind::kNoUser &&
            FindSteamRoot(scratch / "no-such-steam").empty(),
        "steam: the made-up Steam folder found (and none where there is none)");
  ShortcutSpec spec;
  spec.exe = prog / kGameExeName;
  spec.start_dir = prog;
  spec.icon = spec.exe;
  const fs::path art = SteamArtFolder(prog);
  std::vector<std::string> phases;
  auto phase = [&](const std::string& p) { phases.push_back(p); };
  Check(AddToSteam(spec, art, home, true, phase).kind == SteamResult::Kind::kNoUser,
        "steam: nobody signed in: Sign in to Steam once");
  const uint64_t id64 = 76561198000000777ull;
  std::ofstream(root / "config" / "loginusers.vdf", std::ios::binary)
      << "\"users\"\n{\n\t\"" << id64 << "\"\n\t{\n\t\t\"AccountName\"\t\t\"x\"\n\t\t\"MostRecent\"\t\t\"1\"\n\t}\n}\n";
  file = SteamShortcutsFile(home);
  const fs::path grid = file.parent_path() / "grid";
  Check(file == root / "userdata" / std::to_string(uint32_t(id64 - 76561197960265728ull)) / "config" / "shortcuts.vdf",
        "steam: the signed-in user's shortcuts.vdf");
  fs::create_directories(file.parent_path(), ec);
  const std::vector<uint8_t> original = Bytes(WindowsShortcutsVdf(emu));
  auto write_file = [&](const std::vector<uint8_t>& b) {
    std::ofstream(file, std::ios::binary | std::ios::trunc)
        .write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
  };
  write_file(original);
  const uint32_t appid = ShortcutAppId(SteamQuoted(spec.exe), "FM4ever");
  auto grid_count = [&] {
    int n = 0;
    for (const fs::path& f : GridArtFiles(grid, appid)) n += fs::is_regular_file(f, ec) ? 1 : 0;
    return n;
  };

  // Steam closed: added at once, the file backed up, the four pictures copied; Steam neither closed nor started.
#ifdef _WIN32
  const std::string start_dir = "\"" + PathToUtf8(prog) + "\\\"";  // Steam's Windows form, the last backslash kept
#else
  const std::string start_dir = "\"" + PathToUtf8(prog) + "\"";
#endif
  SteamResult r = AddToSteam(spec, art, home, false, phase);
  VdfNode now;
  bool read = ParseBinaryVdf(ReadAll(file), &now, &err);
  const VdfNode* ours = read ? ShortcutEntry(now, 1) : nullptr;
  Check(r.kind == SteamResult::Kind::kAdded && ours && ours->U32("appid") == appid &&
            ours->Str("Exe") == SteamQuoted(spec.exe) && ours->Str("StartDir") == start_dir &&
            ReadAll(file.parent_path() / "shortcuts.vdf.fm4ever-backup") == original && grid_count() == 4 &&
            ReadAll(grid / (std::to_string(appid) + "p.png")) == Bytes("portrait") &&
            ReadAll(grid / (std::to_string(appid) + "_logo.png")) == Bytes("logo") && closes == 0 && starts == 0,
        "steam: Steam closed: FM4ever added, the file backed up, the four pictures in the grid folder " + r.detail);
  const std::vector<uint8_t> with_ours = ReadAll(file);
  Check(AddToSteam(spec, art, home, false, phase).kind == SteamResult::Kind::kAlready && ReadAll(file) == with_ours &&
            SteamHasShortcut(prog, home),
        "steam: added again: already in the library, nothing written");
  r = RemoveFromSteam(prog, home, true, nullptr);
  Check(r.kind == SteamResult::Kind::kRemoved && ReadAll(file) == original && grid_count() == 0 && !SteamHasShortcut(prog, home) &&
            RemoveFromSteam(prog, home, true, nullptr).kind == SteamResult::Kind::kNothing && closes == 0,
        "steam: removed: the file as it was, the pictures gone; removed again: nothing to do " + r.detail);

  // The player's own picture is kept.
  fs::create_directories(grid, ec);
  std::ofstream(grid / (std::to_string(appid) + "_hero.png"), std::ios::binary) << "players";
  AddToSteam(spec, art, home, false, phase);
  Check(ReadAll(grid / (std::to_string(appid) + "_hero.png")) == Bytes("players") && grid_count() == 4,
        "steam: a picture the player put there is kept");
  RemoveFromSteam(prog, home, true, nullptr);
  write_file(original);

  // Steam running: asked first, nothing written; then closed (it writes its own file on exit, read again after),
  // FM4ever added, Steam started again.
  running = true;
  r = AddToSteam(spec, art, home, false, phase);
  Check(r.kind == SteamResult::Kind::kNeedsClose && ReadAll(file) == original && closes == 0 && starts == 0,
        "steam: Steam running: the player is asked first, nothing written");
  const std::string emu_played = WindowsShortcutEntry("0", 0x8ABCDEF1u, "Some Emulator",
                                                      "C:\\Program Files (x86)\\Emu\\emu.exe",
                                                      "C:\\Program Files (x86)\\Emu\\", 1764000000u);
  on_exit = Bytes(WindowsShortcutsVdf(emu_played));
  phases.clear();
  r = AddToSteam(spec, art, home, true, phase);
  read = ParseBinaryVdf(ReadAll(file), &now, &err);
  Check(r.kind == SteamResult::Kind::kAdded && read && ShortcutCount(now) == 2 &&
            ShortcutEntry(now, 0)->U32("LastPlayTime") == 1764000000u && ShortcutEntry(now, 1)->U32("appid") == appid &&
            closes == 1 && starts == 1 && running && phases == std::vector<std::string>{"Closing Steam\xE2\x80\xA6"},
        "steam: Steam running, the player said yes: closed, its exit's file kept, FM4ever added, Steam started again");
  on_exit.clear();
  r = RemoveFromSteam(prog, home, true, nullptr);
  Check(r.kind == SteamResult::Kind::kRemoved && closes == 2 && starts == 2 && running &&
            ReadAll(file) == Bytes(WindowsShortcutsVdf(emu_played)),
        "steam: removed with Steam running: closed, removed, started again");
  // Steam that doesn't close: nothing written, not started.
  close_works = false;
  const std::vector<uint8_t> before = ReadAll(file);
  r = AddToSteam(spec, art, home, true, phase);
  Check(r.kind == SteamResult::Kind::kNotClosed && ReadAll(file) == before && starts == 2,
        "steam: Steam didn't close: nothing written");
  SetSteamProcessHooksForTests({});
  fs::remove_all(base, ec);
  fs::remove_all(prog, ec);
}

// Packages and executables that try to write or read outside their bounds, cut short or cyclic; installs that meet
// a changed package or a held file.
// FM4's LZX encoder, built into the core library for the Photo Studio's step (native/fm4lzxenc.c, FM4NATIVE_STATIC).
extern "C" {
size_t fm4lzx_compress_bound(size_t n);
int fm4lzx_compress(const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size, int chain, int nice,
                    char* err, size_t err_size);
}

// The Photo Studio's step (fm4setup/studio_kit.h) on a made-up kit: a source file whole, ranges of a source
// mixed with a piece's bytes, a piece stored with FM4's LZX, the header; checked by SHA-256, installed with the swap,
// refused (the installed one kept) when a Disc 1 file differs, removed; the inventory's row and the state's lights.
// The Forza zips are checked on the real kit against the Python assembler.
static void StudioKitTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "studio kit";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& p, const std::vector<uint8_t>& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto bytes = [](size_t n, uint8_t seed, size_t period = 0) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + (period ? i % period : i * 7 + (i >> 9)));
    return v;
  };
  auto sha256 = [](const std::vector<uint8_t>& d) {
    Sha256 h;
    h.Update(d.data(), d.size());
    const Sha256Digest dg = h.Final();
    std::string s;
    char b[3];
    for (uint8_t c : dg) {
      std::snprintf(b, sizeof b, "%02x", c);
      s += b;
    }
    return s;
  };
  const std::string pkg = "4d53091054720099";
  const fs::path game = base / "game", kit = base / "kit";
  const std::vector<uint8_t> src_a = bytes(300, 3), src_b = bytes(50, 9);
  write(game / "Media" / "tracks" / "A" / "src.bin", src_a);
  write(game / "Media" / "b.bin", src_b);
  const std::vector<uint8_t> piece0 = bytes(100, 40), piece1 = bytes(4000, 1, 37);
  std::vector<uint8_t> packed1(fm4lzx_compress_bound(piece1.size()));
  size_t packed1_size = 0;
  char lerr[128] = {};
  const int lrc = fm4lzx_compress(piece1.data(), piece1.size(), packed1.data(), packed1.size(), &packed1_size, 32, 96, lerr,
                                  sizeof lerr);
  packed1.resize(packed1_size);
  Check(lrc == 0 && packed1_size < piece1.size(), "studio kit: the test piece packs with FM4's LZX");
  write(kit / "00-p.fzp", piece0);
  write(kit / "01-q.fzp", packed1);
  std::vector<uint8_t> mixed(src_a.begin() + 10, src_a.begin() + 50);
  mixed.insert(mixed.end(), piece0.begin(), piece0.end());
  mixed.insert(mixed.end(), src_a.begin() + 200, src_a.begin() + 220);
  auto manifest = [&](const std::string& extra_output) {
    std::string m = "{\"format\": 1, \"key\": \"t\", \"package\": \"" + pkg + "\", \"sources\": [";
    m += "{\"id\": \"a\", \"path\": \"Media/tracks/A/src.bin\", \"size\": 300, \"sha1\": \"" +
         ToHex(Sha1::Of(src_a.data(), src_a.size())) + "\"},";
    m += "{\"id\": \"b\", \"path\": \"media/B.bin\", \"size\": 50, \"sha1\": \"" + ToHex(Sha1::Of(src_b.data(), src_b.size())) +
         "\"}], \"pieces\": [";
    m += "{\"file\": \"00-p.fzp\", \"size\": 100, \"packed\": 100, \"method\": 0, \"crc32\": 0, \"sha256\": \"" + sha256(piece0) +
         "\"},";
    m += "{\"file\": \"01-q.fzp\", \"size\": 4000, \"packed\": " + std::to_string(packed1_size) +
         ", \"method\": 21, \"crc32\": 0, \"sha256\": \"" + sha256(piece1) + "\"}], \"outputs\": [";
    const std::string dir = "00000002/" + pkg + "/Media/";
    m += "{\"path\": \"" + dir + "whole.bin\", \"size\": 50, \"sha256\": \"" + sha256(src_b) + "\", \"source\": \"b\"},";
    m += "{\"path\": \"" + dir + "mixed.bin\", \"size\": 160, \"sha256\": \"" + sha256(mixed) +
         "\", \"parts\": [[\"s\", \"a\", \"\", 10, 40], [\"k\", 0, 0, 100], [\"s\", \"a\", \"\", 200, 20]]},";
    m += "{\"path\": \"" + dir + "lzx.bin\", \"size\": 4000, \"sha256\": \"" + sha256(piece1) + "\", \"piece\": 1},";
    m += extra_output;
    m += "{\"path\": \"Headers/00000002/" + pkg + ".header\", \"size\": 100, \"sha256\": \"" + sha256(piece0) +
         "\", \"piece\": 0}]}";
    return m;
  };
  {
    std::ofstream(kit / "manifest.json", std::ios::binary | std::ios::trunc) << manifest("");
  }
  StudioKit k;
  std::string err;
  Check(LoadStudioKit(kit, k, &err) && k.package == pkg && k.outputs.size() == 4 && k.pieces.size() == 2 &&
            k.sources.size() == 2 && k.InstalledBytes() == 50 + 160 + 4000 + 100,
        "studio kit: the manifest is read (" + err + ")");
  // assembled under a folder, every file as made up (a source found though its case differs: media/B.bin)
  StudioAssembleOptions o;
  o.jobs = 4;
  const fs::path out = base / "out";
  Check(AssembleStudio(k, game, out, o, &err) && ReadAll(out / "00000002" / pkg / "Media" / "whole.bin") == src_b &&
            ReadAll(out / "00000002" / pkg / "Media" / "mixed.bin") == mixed &&
            ReadAll(out / "00000002" / pkg / "Media" / "lzx.bin") == piece1 &&
            ReadAll(out / "Headers" / "00000002" / (pkg + ".header")) == piece0,
        "studio kit: assembled, each file checked (" + err + ")");
  // installed: the package and its header in the content store, swapped in whole over an earlier one
  Layout lay;
  lay.paths.user = base / "user";
  lay.paths.game = game;
  Check(!StudioInstalled(lay, pkg), "studio kit: not installed at first");
  write(StudioPackageFolder(lay, pkg) / "Media" / "stale.bin", bytes(5, 1));  // an earlier version's file
  Check(InstallStudio(k, lay, o, &err) && StudioInstalled(lay, pkg) && IsPackageInstalled(lay, pkg) &&
            ReadAll(StudioPackageFolder(lay, pkg) / "Media" / "mixed.bin") == mixed &&
            !fs::exists(StudioPackageFolder(lay, pkg) / "Media" / "stale.bin", ec) &&
            ReadAll(StudioHeaderPath(lay, pkg)) == piece0,
        "studio kit: installed whole, an earlier package's files gone (" + err + ")");
  {
    bool leftovers = false;
    for (fs::directory_iterator it(ContentStore(lay), ec), end; !ec && it != end; it.increment(ec)) {
      leftovers = leftovers || PathToUtf8(it->path().filename()).rfind(".fm4new", 0) == 0;
    }
    Check(!leftovers, "studio kit: no staging folder left beside the content store");
  }
  // a Disc 1 file of another edition: refused before anything is written; the installed one stays
  write(game / "Media" / "b.bin", bytes(50, 10));
  err.clear();
  Check(!InstallStudio(k, lay, o, &err) && err.find("differs") != std::string::npos && StudioInstalled(lay, pkg) &&
            ReadAll(StudioPackageFolder(lay, pkg) / "Media" / "whole.bin") == src_b,
        "studio kit: a changed Disc 1 file is refused and the installed room kept (" + err + ")");
  write(game / "Media" / "b.bin", src_b);
  // a damaged kit file: refused
  {
    std::vector<uint8_t> bad = packed1;
    bad[bad.size() / 2] ^= 0x5A;
    write(kit / "01-q.fzp", bad);
    err.clear();
    Check(!AssembleStudio(k, game, base / "out2", o, &err) && !err.empty(), "studio kit: a damaged piece is refused (" + err + ")");
    write(kit / "01-q.fzp", packed1);
  }
  // the state: installed, and behind when the record's rev is lower than the inventory's
  {
    const fs::path inv_path = base / "inventory.json";
    std::ofstream(inv_path, std::ios::binary | std::ios::trunc)
        << "{\"schema\": 1, \"sources\": [{\"id\": \"fm4.disc1\", \"game\": \"fm4\", \"kind\": \"disc\", "
           "\"display_name\": \"Forza Motorsport 4 Disc 1\"}], \"homespaces\": [{\"key\": \"t\", \"name\": \"The Test Room\", "
           "\"package\": \"" + pkg + "\", \"needs\": [\"fm4.disc1\"], \"size\": 4310, \"line\": \"A room\", \"rev\": 2}]}";
    Inventory inv;
    err.clear();
    Check(LoadInventory(inv_path, inv, &err) && inv.homespaces.size() == 1 && inv.homespaces[0].name == "The Test Room" &&
              inv.homespaces[0].rev == 2 && inv.homespaces[0].size == 4310 && inv.homespaces[0].line == "A room" &&
              inv.homespaces[0].needs == std::vector<std::string>{"fm4.disc1"},
          "studio kit: the inventory's homespaces row is read (" + err + ")");
    ContentState st = ComputeState(inv, lay, ScanResult{});
    Check(st.installed_homespaces.count("t") == 1 && st.behind_homespaces.count("t") == 1,
          "studio kit: installed, and behind with no record (rev 1 < 2)");
    Check(RecordInstalled(PortsRecordPath(lay), {{pkg, 2}}, &err), "studio kit: the rev recorded");
    st = ComputeState(inv, lay, ScanResult{});
    Check(st.installed_homespaces.count("t") == 1 && st.behind_homespaces.empty(), "studio kit: up to date once recorded");
  }
  // removed: the package and its header, nothing else
  err.clear();
  Check(RemoveStudio(lay, pkg, &err) && !StudioInstalled(lay, pkg) && !fs::exists(StudioHeaderPath(lay, pkg), ec) &&
            fs::exists(PortsRecordPath(lay), ec),
        "studio kit: removed (" + err + ")");
  // an output outside its package: the manifest is refused
  {
    std::ofstream(kit / "manifest.json", std::ios::binary | std::ios::trunc)
        << manifest("{\"path\": \"00000002/4d53091048000001/Media/x.bin\", \"size\": 50, \"sha256\": \"\", \"source\": \"b\"},");
    StudioKit bad;
    Check(!LoadStudioKit(kit, bad, &err) && err.find("outside") != std::string::npos,
          "studio kit: an output outside its own package is refused (" + err + ")");
    std::ofstream(kit / "manifest.json", std::ios::binary | std::ios::trunc)
        << manifest("{\"path\": \"00000002/" + pkg + "/../x.bin\", \"size\": 50, \"sha256\": \"\", \"source\": \"b\"},");
    Check(!LoadStudioKit(kit, bad, &err), "studio kit: an output with .. is refused");
  }
  fs::remove_all(base, ec);
}

// Two of FM4ever's own homespaces side by side (The Photo Studio and a second room, each its own kit folder by its
// key and its own package): both installed in one content store from their kits, the inventory's two rows and the
// state's lights kept apart, one updated (rev) and one removed without touching the other.
static void RoomKitsTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "room kits";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& p, const std::string& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << d;
  };
  auto sha256 = [](const std::string& d) {
    Sha256 h;
    h.Update(reinterpret_cast<const uint8_t*>(d.data()), d.size());
    std::string s;
    char b[3];
    for (uint8_t c : h.Final()) {
      std::snprintf(b, sizeof b, "%02x", c);
      s += b;
    }
    return s;
  };
  const fs::path game = base / "game", exe = base / "setup";
  const std::string shared = "Mountain Pass's settings, as on Disc 1";
  write(game / "Media" / "tracks" / "HomeSpace07" / "TrackSettings.xml", shared);
  struct Room {
    std::string key, package, folder, art, header;
  };
  const Room rooms[2] = {{"studio", "4d53091054720098", "HomeSpace06", "the studio's picture", "studio header"},
                         {"second", "4d53091054720097", "HomeSpace09", "the second room's picture", "second header"}};
  for (const Room& r : rooms) {
    const fs::path kit = StudioKitFolder(exe, r.key);
    write(kit / "00-art.fzp", r.art);
    write(kit / "01-h.fzp", r.header);
    const std::string dir = "00000002/" + r.package + "/Media/";
    std::string m = "{\"format\": 1, \"key\": \"" + r.key + "\", \"package\": \"" + r.package + "\", \"sources\": [";
    m += "{\"id\": \"mp_settings\", \"path\": \"Media/tracks/HomeSpace07/TrackSettings.xml\", \"size\": " +
         std::to_string(shared.size()) + ", \"sha1\": \"" + ToHex(Sha1::Of(reinterpret_cast<const uint8_t*>(shared.data()), shared.size())) +
         "\"}], \"pieces\": [";
    m += "{\"file\": \"00-art.fzp\", \"size\": " + std::to_string(r.art.size()) + ", \"packed\": " + std::to_string(r.art.size()) +
         ", \"method\": 0, \"crc32\": 0, \"sha256\": \"" + sha256(r.art) + "\"},";
    m += "{\"file\": \"01-h.fzp\", \"size\": " + std::to_string(r.header.size()) + ", \"packed\": " +
         std::to_string(r.header.size()) + ", \"method\": 0, \"crc32\": 0, \"sha256\": \"" + sha256(r.header) + "\"}], \"outputs\": [";
    m += "{\"path\": \"" + dir + "Tracks/" + r.folder + "/TrackSettings.xml\", \"size\": " + std::to_string(shared.size()) +
         ", \"sha256\": \"" + sha256(shared) + "\", \"source\": \"mp_settings\"},";
    m += "{\"path\": \"" + dir + "art.xds\", \"size\": " + std::to_string(r.art.size()) + ", \"sha256\": \"" + sha256(r.art) +
         "\", \"piece\": 0},";
    m += "{\"path\": \"Headers/00000002/" + r.package + ".header\", \"size\": " + std::to_string(r.header.size()) +
         ", \"sha256\": \"" + sha256(r.header) + "\", \"piece\": 1}]}";
    write(kit / "manifest.json", m);
  }
  Check(StudioKitFolder(exe, "second").filename() == "second" && StudioKitFolder(exe, "second").parent_path().filename() == "kit",
        "room kits: each room's kit in its own folder by its key");
  Layout lay;
  lay.paths.user = base / "user";
  lay.paths.game = game;
  StudioAssembleOptions o;
  o.jobs = 2;
  std::string err;
  for (const Room& r : rooms) {
    StudioKit k;
    err.clear();
    Check(LoadStudioKit(StudioKitFolder(exe, r.key), k, &err) && k.package == r.package && InstallStudio(k, lay, o, &err) &&
              ReadAll(StudioPackageFolder(lay, r.package) / "Media" / "art.xds") ==
                  std::vector<uint8_t>(r.art.begin(), r.art.end()),
          "room kits: " + r.key + " put together and installed (" + err + ")");
  }
  Check(StudioInstalled(lay, rooms[0].package) && StudioInstalled(lay, rooms[1].package),
        "room kits: both rooms installed side by side");
  const fs::path inv_path = base / "inventory.json";
  std::ofstream(inv_path, std::ios::binary | std::ios::trunc)
      << "{\"schema\": 1, \"sources\": [{\"id\": \"fm4.disc1\", \"game\": \"fm4\", \"kind\": \"disc\", "
         "\"display_name\": \"Forza Motorsport 4 Disc 1\"}], \"homespaces\": ["
         "{\"key\": \"studio\", \"name\": \"The Photo Studio\", \"package\": \"" + rooms[0].package +
         "\", \"needs\": [\"fm4.disc1\"], \"size\": 100, \"line\": \"An extra homespace for your garage and paint shop\", \"rev\": 1},"
         "{\"key\": \"second\", \"name\": \"Second Room\", \"package\": \"" + rooms[1].package +
         "\", \"needs\": [\"fm4.disc1\"], \"size\": 200, \"line\": \"An extra homespace for your garage\", \"rev\": 2}]}";
  Inventory inv;
  err.clear();
  Check(LoadInventory(inv_path, inv, &err) && inv.homespaces.size() == 2 && inv.homespaces[0].key == "studio" &&
            inv.homespaces[1].key == "second" && inv.homespaces[1].name == "Second Room" && inv.homespaces[1].rev == 2,
        "room kits: the inventory's two homespaces rows are read in order (" + err + ")");
  Check(RecordInstalled(PortsRecordPath(lay), {{rooms[0].package, 1}, {rooms[1].package, 1}}, &err), "room kits: revs recorded");
  ContentState st = ComputeState(inv, lay, ScanResult{});
  Check(st.installed_homespaces == std::set<std::string>{"studio", "second"} &&
            st.behind_homespaces == std::set<std::string>{"second"},
        "room kits: both installed; only the room with a newer rev is behind");
  err.clear();
  Check(RemoveStudio(lay, rooms[1].package, &err) && !StudioInstalled(lay, rooms[1].package) &&
            StudioInstalled(lay, rooms[0].package) &&
            ReadAll(StudioPackageFolder(lay, rooms[0].package) / "Media" / "art.xds") ==
                std::vector<uint8_t>(rooms[0].art.begin(), rooms[0].art.end()),
        "room kits: one room removed, the other untouched (" + err + ")");
  st = ComputeState(inv, lay, ScanResult{});
  Check(st.installed_homespaces == std::set<std::string>{"studio"} && st.behind_homespaces.empty(),
        "room kits: the state follows the removal");
  fs::remove_all(base, ec);
}

// The shared strings pack's revision (inventory "strings_pack", the names cache's "strings_rev"): an installed pack built
// at a lower one is behind, and setup makes it again with no question (after an update's game code, or with any
// install); no pack, no names cache or the same revision: nothing to make.
static void StringsPackRevTests(const fs::path& repo, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "strings pack rev";
  fs::remove_all(base, ec);
  fs::create_directories(base / "user", ec);
  const fs::path inv_path = base / "inventory.json";
  // (an inventory of earlier also had "update_name", the offer's words: still read without complaint)
  std::ofstream(inv_path, std::ios::binary | std::ios::trunc)
      << "{\"schema\": 1, \"sources\": [{\"id\": \"fm4.disc1\", \"game\": \"fm4\", \"kind\": \"disc\", "
         "\"display_name\": \"Forza Motorsport 4 Disc 1\"}], \"strings_pack\": {\"package\": \"4D5309104800FFFF\", "
         "\"rev\": 2, \"update_name\": \"the manufacturer logos\"}}";
  Inventory inv;
  std::string err;
  Check(LoadInventory(inv_path, inv, &err) && inv.strings_package == "4d5309104800ffff" && inv.strings_rev == 2,
        "strings pack rev: the inventory's strings_pack is read (" + err + ")");
  {
    // the shipped inventory: revision 3 (the career opponents), no offer's words any more
    Inventory shipped;
    std::string serr;
    const bool loaded = LoadInventory(repo / "content" / "inventory.json", shipped, &serr);
    Check(loaded && shipped.strings_package == "4d5309104800ffff" && shipped.strings_rev >= 3,
          "strings pack rev: content\\inventory.json's strings pack is at revision 3 or later (" + serr + ")");
  }
  Layout lay;
  lay.paths.user = base / "user";
  lay.paths.game = base / "game";
  auto cache = [&](const std::string& text) {
    std::ofstream(lay.paths.user / kNamesCacheName, std::ios::binary | std::ios::trunc) << text;
  };
  {
    const ContentState s = ComputeState(inv, lay, ScanResult{});
    Check(StringsPackBuiltRev(lay) == -1 && !s.strings_behind && s.strings_missing,
          "strings pack rev: no names cache and no pack (an install with none of the ported content): the pack is missing, "
          "built with the next install (the make logos)");
  }
  cache("{\"cars\": {}, \"strings_rev\": 1}");
  {
    const ContentState s = ComputeState(inv, lay, ScanResult{});
    Check(StringsPackBuiltRev(lay) == 1 && !s.strings_behind && s.strings_missing,
          "strings pack rev: a names cache but no pack installed: missing, not behind");
  }
  const fs::path store = ContentStore(lay);
  fs::create_directories(store / "00000002" / "4d5309104800ffff", ec);
  fs::create_directories(store / "Headers" / "00000002", ec);
  std::ofstream(store / "Headers" / "00000002" / "4d5309104800ffff.header", std::ios::binary) << "h";
  Check(ComputeState(inv, lay, ScanResult{}).strings_behind && !ComputeState(inv, lay, ScanResult{}).strings_missing,
        "strings pack rev: the installed pack built at rev 1 is behind: made again");
  cache("{\"cars\": {}}");
  Check(StringsPackBuiltRev(lay) == 0 && ComputeState(inv, lay, ScanResult{}).strings_behind,
        "strings pack rev: a names cache from before the revision (0.7.6) counts as 0: behind, made again");
  cache("{\"cars\": {}, \"strings_rev\": 2}");
  Check(!ComputeState(inv, lay, ScanResult{}).strings_behind, "strings pack rev: built at the inventory's rev: up to date");
  fs::remove(lay.paths.user / kNamesCacheName, ec);
  Check(!ComputeState(inv, lay, ScanResult{}).strings_behind && !ComputeState(inv, lay, ScanResult{}).strings_missing,
        "strings pack rev: no names cache to rebuild it from: not offered");
  // an inventory without strings_pack (an older setup's): never offered
  Inventory old_inv = inv;
  old_inv.strings_rev = 0;
  fs::remove_all(store / "00000002" / "4d5309104800ffff", ec);
  Check(!ComputeState(old_inv, lay, ScanResult{}).strings_missing && !ComputeState(old_inv, lay, ScanResult{}).strings_behind,
        "strings pack rev: no revision in the inventory: nothing offered");
  fs::remove_all(base, ec);
}

static void ArchiveSafetyTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "archive safety";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  auto write = [](const fs::path& p, const std::vector<uint8_t>& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto bytes = [](size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 7 + (i >> 9));
    return v;
  };
  auto any_named = [&](const fs::path& root, const std::string& name) {
    std::error_code e;
    for (fs::recursive_directory_iterator it(root, e), end; !e && it != end; it.increment(e)) {
      if (PathToUtf8(it->path().filename()) == name) return true;
    }
    return false;
  };

  // The name rule and the last check before a write.
  Check(NamePartProblem("ForzaProfile").empty() && NamePartProblem("4D53091048000614").empty() &&
            NamePartProblem("40_pri_65.zip").empty() && NamePartProblem("$SystemUpdate").empty() &&
            NamePartProblem("a b.c").empty() && NamePartProblem("console").empty() && NamePartProblem("COM").empty(),
        "names: an Xbox file system's own names pass");
  bool refused_all = true;
  for (const char* n : {"", ".", "..", "a/b", "a\\b", "C:", "C:x", "x.", "x ", ".. ", "CON", "con.txt", "Nul", "LPT1",
                        "com9.bin", "aux .x", "CONIN$"}) {
    refused_all = refused_all && !NamePartProblem(n).empty();
  }
  Check(refused_all && !NamePartProblem(std::string("a\0b", 3)).empty() && !NamePartProblem("a\tb").empty(),
        "names: . and .., separators, drive colons, control characters, a trailing dot or space, device names refused");
  Check(PathStaysInside(base / "a" / "b", base) && PathStaysInside(base / "a", base / "") &&
            !PathStaysInside(base, base) && !PathStaysInside(base / ".." / "x", base) &&
            !PathStaysInside(base / "a" / ".." / ".." / "x", base) && !PathStaysInside(base / "/abs", base) &&
            !PathStaysInside(base / "a" / "..", base),
        "paths: only a path below the folder stays inside it");

  // A save: a good one is read and imported.
  const std::vector<uint8_t> profile = bytes(5000, 1), playerdb = bytes(300, 2);
  const uint64_t xuid = 0xE000000000000ABCull;
  const fs::path good = base / "saves" / "ForzaProfile";
  write(good, MakeStfs({{"ForzaProfile", false, 0xFFFF, profile}, {"PlayerDatabase", false, 0xFFFF, playerdb}},
                       kContentTypeSavedGame, xuid));
  Layout lay;
  lay.paths.user = base / "user";
  SaveInfo si;
  std::string err;
  const bool imported = InspectSave(good, si, &err) && ImportSave(si, lay, &err);
  Check(imported && ReadAll(SaveFolder(lay, si) / "ForzaProfile") == profile &&
            ReadAll(SaveFolder(lay, si) / "PlayerDatabase") == playerdb,
        "crafted save: a good one is read and imported (" + err + ")");
  {
    std::error_code mec;
    Check(fs::exists(lay.paths.user / "E000000000000ABC" / "4D530910" / "FM4ever-imported.txt", mec),
          "crafted save: the import leaves the Forza Faithful marker");
  }

  // A save whose folders are named "..": refused before anything is written, wherever it would have gone.
  {
    const fs::path evil = base / "saves" / "Escape";
    write(evil, MakeStfs({{"ForzaProfile", false, 0xFFFF, profile},
                          {"PlayerDatabase", false, 0xFFFF, playerdb},
                          {"..", true, 0xFFFF, {}},
                          {"..", true, 2, {}},
                          {"..", true, 3, {}},
                          {"escaped.bat", false, 4, bytes(100, 3)}},
                         kContentTypeSavedGame, xuid));
    SaveInfo es;
    std::string e1, e2;
    const bool inspected = InspectSave(evil, es, &e1);
    SaveInfo forced = si;  // as if the inspection had passed
    forced.package = evil;
    forced.name = "Escape";
    const bool imported2 = ImportSave(forced, lay, &e2);
    StfsPackage p;
    std::string e3;
    const bool opened = p.Open(evil, &e3);
    Check(!inspected && !imported2 && !opened && e3.find("not allowed") != std::string::npos &&
              !any_named(base, "escaped.bat"),
          "crafted save: '..' folders refused, nothing written (" + e3 + ")");
    (void)e1;
    (void)e2;
  }

  // A content package with an absolute name, a backslash and a drive colon: refused by Open and by the install.
  Layout store_lay;
  store_lay.paths.user = base / "store user";
  for (const char* bad : {"C:evil", "a\\..\\..\\evil", "evil."}) {
    const fs::path pkg = base / "packs" / "bad name";
    write(pkg, MakeStfs({{"Media", true, 0xFFFF, {}}, {bad, false, 0, bytes(64, 4)}}, kContentTypeMarketplace));
    InstallItem it;
    it.kind = InstallItem::Kind::kPackage;
    it.package = pkg;
    it.install_name = "4D5309104800BAD0";
    it.display_name = "a bad pack";
    std::string e;
    const bool refused = !InstallPackage(it, store_lay, {}, &e);
    Check(refused && e.find("not allowed") != std::string::npos && !any_named(base, "evil") &&
              !fs::exists(ContentStore(store_lay) / "00000002" / it.install_name, ec),
          std::string("crafted package: the name '") + bad + "' refused (" + e + ")");
  }

  // Folders inside themselves: refused. A chained file whose block names itself: read to its size, then done.
  {
    const fs::path self = base / "packs" / "self parent";
    write(self, MakeStfs({{"a", true, 0, {}}, {"x", false, 0, bytes(10, 5)}}, kContentTypeMarketplace));
    const fs::path pair = base / "packs" / "parent loop";
    write(pair, MakeStfs({{"a", true, 1, {}}, {"b", true, 0, {}}, {"x", false, 1, bytes(10, 5)}}, kContentTypeMarketplace));
    StfsPackage p1, p2;
    std::string e1, e2;
    Check(!p1.Open(self, &e1) && !p2.Open(pair, &e2) && e1.find("inside itself") != std::string::npos &&
              e2.find("inside itself") != std::string::npos,
          "crafted package: a folder inside itself (directly, or through another) refused");
    const fs::path loop = base / "packs" / "chain loop";
    write(loop, MakeStfs({{"loop.bin", false, 0xFFFF, bytes(3 * 0x1000, 6), true}}, kContentTypeMarketplace, 0, 0));
    StfsPackage p3;
    std::string e3;
    const bool done = p3.Open(loop, &e3) && p3.Extract(base / "out loop", {}, &e3);
    Check(done && fs::file_size(base / "out loop" / "loop.bin", ec) == 3 * 0x1000,
          "crafted package: a block chain that loops ends at the file's size");
  }

  // A package cut short: in the file table, in a file's last block, after the file table.
  {
    const std::vector<uint8_t> whole = MakeStfs({{"Media", true, 0xFFFF, {}}, {"x.bin", false, 0, bytes(5000, 7)}},
                                                kContentTypeMarketplace);
    bool all_failed = true;
    std::string why;
    for (size_t cut : {size_t(0x2800), size_t(0x4200), size_t(0x3000)}) {
      const fs::path pkg = base / "packs" / ("cut " + std::to_string(cut));
      write(pkg, std::vector<uint8_t>(whole.begin(), whole.begin() + std::ptrdiff_t(cut)));
      StfsPackage p;
      std::string e;
      const bool ok = p.Open(pkg, &e) && p.Extract(base / ("out cut " + std::to_string(cut)), {}, &e);
      all_failed = all_failed && !ok && !e.empty();
      why += (why.empty() ? "" : "; ") + e;
    }
    Check(all_failed, "crafted package: cut short, refused with a reason (" + why + ")");
  }

  // A package file installed only when its whole SHA-1 is the inventory's; an installed pack replaced only once the
  // new copy is in place, and kept whole when it can't be moved aside.
  {
    const std::vector<uint8_t> v1 = bytes(9000, 8), v2 = bytes(7000, 9);
    const fs::path pkg1 = base / "packs" / "v1", pkg2 = base / "packs" / "v2";
    write(pkg1, MakeStfs({{"Media", true, 0xFFFF, {}}, {"x.bin", false, 0, v1}}, kContentTypeMarketplace));
    write(pkg2, MakeStfs({{"Media", true, 0xFFFF, {}}, {"x.bin", false, 0, v2}}, kContentTypeMarketplace));
    auto sha_of = [](const fs::path& p) {
      const std::vector<uint8_t> d = ReadAll(p);
      return ToHex(Sha1::Of(d.data(), d.size()));
    };
    InstallItem it;
    it.kind = InstallItem::Kind::kPackage;
    it.install_name = "4D53091048ABCDEF";
    it.display_name = "a test pack";
    it.package = pkg1;
    it.sha1 = sha_of(pkg1);
    const fs::path installed = ContentStore(store_lay) / "00000002" / it.install_name;
    const fs::path marker = MarkerFolder(store_lay) / it.install_name;
    std::string e;
    const bool first = InstallPackage(it, store_lay, {}, &e);
    Check(first && ReadAll(installed / "Media" / "x.bin") == v1 && fs::exists(marker, ec),
          "package: installed when its SHA-1 is the inventory's " + e);
    InstallItem changed = it;
    changed.package = pkg2;  // another file, the first one's SHA-1 expected
    e.clear();
    const bool refused_changed = !InstallPackage(changed, store_lay, {}, &e);
    Check(refused_changed && e.find("SHA-1 doesn't match") != std::string::npos &&
              ReadAll(installed / "Media" / "x.bin") == v1 && fs::exists(marker, ec),
          "package: a changed package file refused by its whole SHA-1, the installed one kept (" + e.substr(0, 90) + ")");
    InstallItem next = it;
    next.package = pkg2;
    next.sha1 = sha_of(pkg2);
#ifdef _WIN32
    {
      // a file of the installed pack held open (a preview pane, antivirus): it can't be moved aside
      HANDLE h = CreateFileW((installed / "Media" / "x.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
      e.clear();
      const bool refused = !InstallPackage(next, store_lay, {}, &e);
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
      Check(h != INVALID_HANDLE_VALUE && refused && ReadAll(installed / "Media" / "x.bin") == v1 && fs::exists(marker, ec),
            "package: an installed pack with a file held open stays whole (" + e + ")");
    }
#endif
    e.clear();
    std::vector<std::string> store_names;
    const bool replaced = InstallPackage(next, store_lay, {}, &e);
    for (fs::directory_iterator d(ContentStore(store_lay) / "00000002", ec), end; !ec && d != end; d.increment(ec)) {
      store_names.push_back(PathToUtf8(d->path().filename()));
    }
    Check(replaced && ReadAll(installed / "Media" / "x.bin") == v2 && fs::exists(marker, ec) &&
              store_names == std::vector<std::string>{it.install_name} &&
              !fs::exists(store_lay.paths.user / "fm4_setup_staging", ec),
          "package: replaced once whole, nothing left beside it (" + e + ")");
  }

  // The title update's folder (Disc 1's swap is the same): replaced only once the new copy is in place.
  {
    Layout tl;
    tl.paths.game = base / "tu install" / "game";  // not there: the .xexp files have nowhere to go
    tl.paths.update = base / "tu install" / "update";
    auto make_tu = [&](const fs::path& dir, uint8_t seed) {
      write(dir / "default.xexp", bytes(700, seed));
      write(dir / "media.zip", bytes(900, uint8_t(seed + 1)));
    };
    make_tu(base / "tu one", 10);
    make_tu(base / "tu two", 20);
    InstallItem tu;
    tu.kind = InstallItem::Kind::kTitleUpdate;
    tu.display_name = "the update";
    tu.package = base / "tu one";
    std::string e;
    Check(InstallTitleUpdate(tu, tl, [](uint64_t, const char*) {}, &e) &&
              ReadAll(tl.paths.update / "default.xexp") == bytes(700, 10),
          "title update folder: installed (" + e + ")");
    tu.package = base / "tu two";
#ifdef _WIN32
    {
      HANDLE h = CreateFileW((tl.paths.update / "media.zip").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
      e.clear();
      const bool refused = !InstallTitleUpdate(tu, tl, [](uint64_t, const char*) {}, &e);
      if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
      Check(h != INVALID_HANDLE_VALUE && refused && ReadAll(tl.paths.update / "default.xexp") == bytes(700, 10) &&
                ReadAll(tl.paths.update / "media.zip") == bytes(900, 11),
            "title update folder: the installed one with a file held open stays whole (" + e + ")");
    }
#endif
    e.clear();
    fs::path old = tl.paths.update;
    old += ".setup-old";
    Check(InstallTitleUpdate(tu, tl, [](uint64_t, const char*) {}, &e) &&
              ReadAll(tl.paths.update / "default.xexp") == bytes(700, 20) && !fs::exists(old, ec),
          "title update folder: replaced once whole, the old copy gone (" + e + ")");
  }

  // An execution-info offset near 4 GB: refused, never wrapped past the bounds check.
  {
    std::vector<uint8_t> x = FakeXex(0x26FF1101, 1, 2);
    XexInfo info;
    const bool good_ok = ParseXexInfo(x.data(), x.size(), info) && info.media_id == 0x26FF1101;
    bool wrapped_refused = true;
    for (uint32_t off : {0xFFFFFFE8u, 0xFFFFFFF0u, 0xFFFFFFFFu, uint32_t(x.size() - 0x17), uint32_t(x.size())}) {
      for (int i = 0; i < 4; ++i) x[0x1C + i] = uint8_t(off >> (24 - 8 * i));
      wrapped_refused = wrapped_refused && !ParseXexInfo(x.data(), x.size(), info);
    }
    Check(good_ok && wrapped_refused, "xex: an execution-info offset past the header is refused, never read");
  }
  fs::remove_all(base, ec);
}

// Another release of a pack (the January Jalopnik Pack's second release): a made-up pack published twice, the
// second time with two files changed (one at another size, one at the same size, as the real one's zips are). Either
// release installs as the row, under the row's name, from a package file, a zip or an unpacked folder; an unknown
// copy, a changed file and a folder mixing the two releases' files are refused.
static void PackReleaseTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "pack releases";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  auto write = [](const fs::path& p, const std::vector<uint8_t>& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto bytes = [](size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 7 + (i >> 9));
    return v;
  };
  auto sha = [](const std::vector<uint8_t>& d) { return ToHex(Sha1::Of(d.data(), d.size())); };
  const std::string id_a = "0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A0A", id_b = "0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B0B";
  const std::string name_a = id_a + "4D", name_b = id_b + "4D";
  const std::vector<uint8_t> offer = {' ', '\r', '\n'}, car_a = bytes(9000, 1), strs_a = bytes(5000, 2);
  std::vector<uint8_t> car_b = car_a;  // the same size, other bytes (the real one: its zip entries' times)
  car_b[100] ^= 0x55;
  const std::vector<uint8_t> strs_b = bytes(4800, 3);
  auto package = [&](const std::vector<uint8_t>& car, const std::vector<uint8_t>& strs, const std::string& id) {
    std::vector<uint8_t> p = MakeStfs({{"Media", true, 0xFFFF, {}}, {"99.puboffer", false, 0, offer}, {"car.zip", false, 0, car},
                                       {"strings.zip", false, 0, strs}},
                                      kContentTypeMarketplace);
    for (size_t i = 0; i < 20; ++i) p[0x32C + i] = uint8_t(std::stoul(id.substr(i * 2, 2), nullptr, 16));  // content id
    return p;
  };
  const std::vector<uint8_t> pkg_a = package(car_a, strs_a, id_a), pkg_b = package(car_b, strs_b, id_b);
  std::vector<uint8_t> car_c = car_a;  // a third copy setup doesn't know: one byte of the car zip changed
  car_c[200] ^= 0x01;
  const std::vector<uint8_t> pkg_c = package(car_c, strs_b, id_b);
  write(base / "files" / name_a, pkg_a);
  write(base / "files" / name_b, pkg_b);
  write(base / "unknown" / name_b, pkg_c);

  // The inventory: the row (release A, its list), the other release's whole-file SHA-1, content id and changed files;
  // a second row whose "release" names a file the pack doesn't have (left out).
  auto row = [&](const char* id, int off, const std::string& changed) {
    return std::string("{\"id\": \"") + id + "\", \"game\": \"fm4\", \"kind\": \"dlc\", \"display_name\": \"A Test Pack\", " +
           "\"size\": " + std::to_string(pkg_a.size()) + ", \"sha1\": \"" + sha(pkg_a) + "\", \"title_id\": \"4D530910\", " +
           "\"content_type\": \"00000002\", \"content_id\": \"" + name_a + "\", \"file_name\": \"" + name_a + "\", " +
           "\"offer\": " + std::to_string(off) + ", \"other_releases\": [{\"content_id\": \"" + name_b + "\", \"sha1\": \"" +
           sha(pkg_b) + "\", \"files_changed\": [" + changed + "]}], \"files\": [" +
           "[\"Media/99.puboffer\", 3, \"" + sha(offer) + "\"], [\"Media/car.zip\", 9000, \"" + sha(car_a) + "\"], " +
           "[\"Media/strings.zip\", 5000, \"" + sha(strs_a) + "\"]], \"header\": {\"display_name\": \"A Test Pack\", " +
           "\"license_mask\": 1}}";
  };
  const std::string changed_b = "[\"Media/car.zip\", 9000, \"" + sha(car_b) + "\"], [\"Media/strings.zip\", 4800, \"" +
                                sha(strs_b) + "\"]";
  std::ofstream(base / "inventory.json", std::ios::binary | std::ios::trunc)
      << "{\"schema\": 1, \"sources\": [" << row("fm4.pack.99", 99, changed_b) << ", "
      << row("fm4.pack.98", 98, "[\"Media/not-in-the-pack.zip\", 1, \"" + sha(offer) + "\"]") << "]}";
  Inventory inv;
  std::string err;
  const bool loaded = LoadInventory(base / "inventory.json", inv, &err);
  const InventorySource* src = loaded ? inv.Find("fm4.pack.99") : nullptr;
  const InventorySource* bad_row = loaded ? inv.Find("fm4.pack.98") : nullptr;
  Check(src && src->other_releases.size() == 1 && src->other_releases[0].files.size() == 3 &&
            src->other_releases[0].files[2].size == 4800 && src->other_releases[0].files[1].sha1 == sha(car_b) &&
            src->other_releases[0].files[0].sha1 == sha(offer) && bad_row && bad_row->other_releases.empty(),
        "other releases: read, each one's list the row's with its changed files in place; one naming a file the pack "
        "hasn't is left out (" + err + ")");
  if (!src) return;
  Check(src->KnownPackageSha1(sha(pkg_a)) && src->KnownPackageSha1(sha(pkg_b)) && !src->KnownPackageSha1(sha(pkg_c)) &&
            !src->KnownPackageSha1("") && src->IsOtherReleaseId(id_b) && src->IsOtherReleaseId(name_b) &&
            !src->IsOtherReleaseId(id_a),
        "other releases: the package SHA-1s and content ids setup knows");

  // Found: the package file by its header's content id, the unpacked folder by its name.
  {
    PackageInfo info;
    const bool read = ReadPackageInfo(base / "files" / name_b, info);
    const InventorySource* m = read ? MatchPackage(inv, info, base / "renamed", pkg_b.size()) : nullptr;
    ScanResult scan;
    ScanPaths({base / "files" / name_b}, inv, scan, nullptr, {});
    const FoundFile* f = scan.ForSource("fm4.pack.99");
    Check(m == src && f && f->problem.empty(), "other releases: a package of the second release found as the row");
  }

  Layout lay;
  lay.paths.user = base / "user";
  const fs::path store = ContentStore(lay) / "00000002";
  auto item_for = [&](const fs::path& package) {
    InstallItem it;
    it.kind = InstallItem::Kind::kPackage;
    it.source_id = src->id;
    it.display_name = src->display_name;
    it.package = package;
    it.size = src->size;
    it.install_name = src->file_name;
    it.sha1 = src->sha1;
    it.src = src;
    return it;
  };
  auto store_names = [&] {
    std::vector<std::string> names;
    for (fs::directory_iterator d(store, ec), end; !ec && d != end; d.increment(ec)) names.push_back(PathToUtf8(d->path().filename()));
    ec.clear();
    return names;
  };
  // The package file: installed as the row, under the row's name; the unknown copy refused, the installed one kept.
  {
    std::string e;
    const bool ok = InstallPackage(item_for(base / "files" / name_b), lay, {}, &e);
    Check(ok && ReadAll(store / name_a / "Media" / "strings.zip") == strs_b && IsPackageInstalled(lay, name_a) &&
              store_names() == std::vector<std::string>{name_a},
          "other releases: the second release's package installed as the row, under its name (" + e + ")");
    e.clear();
    const bool refused = !InstallPackage(item_for(base / "unknown" / name_b), lay, {}, &e);
    Check(refused && e.find("SHA-1 doesn't match") != std::string::npos && e.find(sha(pkg_b)) != std::string::npos &&
              ReadAll(store / name_a / "Media" / "car.zip") == car_b,
          "other releases: an unknown copy refused by its SHA-1, the installed one kept (" + e.substr(0, 70) + ")");
  }
  // In a zip: unzipped, checked, installed the same; the unknown one refused.
  {
    fs::create_directories(base / "zips", ec);
    Check(WriteZip(base / "zips" / "second.zip", {{"Jalopnik/" + name_b, pkg_b, 0}}, false) &&
              WriteZip(base / "zips" / "unknown.zip", {{name_b, pkg_c, 0}}, false),
          "other releases: the test zips written");
    Layout lz;
    lz.paths.user = base / "user zip";
    std::atomic<bool> no{false};
    std::vector<InstallItem> items{item_for(base / "zips" / "second.zip")};
    items[0].member = "Jalopnik/" + name_b;
    std::string e;
    const bool prepared = PrepareInstall(items, &e);
    const InstallOutcome ok = prepared ? InstallPackages(items, lz, no, {}) : InstallOutcome{};
    std::string why;
    Check(prepared && ok.status == InstallStatus::kDone && IsPackageInstalled(lz, name_a) &&
              SameTree(ContentStore(lz) / "00000002" / name_a, store / name_a, &why),
          "other releases: the second release in a zip installed as from its file (" + e + ok.error + why + ")");
    std::vector<InstallItem> bad{item_for(base / "zips" / "unknown.zip")};
    bad[0].member = name_b;
    Layout lu;
    lu.paths.user = base / "user zip unknown";
    const InstallOutcome no_go = PrepareInstall(bad, &e) ? InstallPackages(bad, lu, no, {}) : InstallOutcome{};
    Check(no_go.status == InstallStatus::kFailed && no_go.error.find("SHA-1 doesn't match") != std::string::npos &&
              !IsPackageInstalled(lu, name_a),
          "other releases: an unknown copy in a zip refused");
  }
  // Unpacked folders (a Xenia dump): either release whole installs as the package does; a changed file, and a folder
  // with one file of each release, refused by their SHA-1s.
  {
    const fs::path dumps = base / "dumps" / "00000002";
    for (const auto& [name, pkg] : {std::pair<std::string, fs::path>{name_a, base / "files" / name_a},
                                    std::pair<std::string, fs::path>{name_b, base / "files" / name_b}}) {
      StfsPackage p;
      std::string e;
      Check(p.Open(pkg, &e) && p.Extract(dumps / name, {}, &e), "other releases: unpacked " + name.substr(0, 4) + " " + e);
    }
    const fs::path folder_b = dumps / name_b;
    ScanResult scan;
    ScanPaths({folder_b}, inv, scan, nullptr, {});
    const FoundFile* f = scan.ForSource("fm4.pack.99");
    Check(MatchPackFolder(inv, folder_b) == src && QuickCheckPackFolder(*src, folder_b).ok() &&
              QuickCheckPackFolder(*src, dumps / name_a).ok() && f && f->problem.empty() && f->size == 9000 + 4800 + 3,
          "other releases: the second release's folder found as the row and whole by its list");
    Layout lf;
    lf.paths.user = base / "user folder";
    PackFolderCheck check;
    std::string e, why;
    const bool ok = InstallPackFolder(item_for(folder_b), lf, {}, &check, &e);
    Check(ok && check.ok() && SameTree(ContentStore(lf) / "00000002" / name_a, store / name_a, &why) &&
              IsPackageInstalled(lf, name_a),
          "other releases: the second release's folder installed as its package, under the row's name (" + e + why + ")");
    Layout lr;
    lr.paths.user = base / "user folder row";
    check = {};
    Check(InstallPackFolder(item_for(dumps / name_a), lr, {}, &check, &e) &&
              ReadAll(ContentStore(lr) / "00000002" / name_a / "Media" / "car.zip") == car_a,
          "other releases: the row's own release from a folder still installs (" + e + ")");
    // one file of each: the second release's car zip (same size) with the first's string zip
    const fs::path mixed = base / "mixed" / name_a;
    fs::create_directories(mixed.parent_path(), ec);
    fs::copy(dumps / name_a, mixed, fs::copy_options::recursive, ec);
    write(mixed / "Media" / "car.zip", car_b);
    Layout lm;
    lm.paths.user = base / "user mixed";
    check = {};
    const bool mixed_refused = !InstallPackFolder(item_for(mixed), lm, {}, &check, &e);
    Check(QuickCheckPackFolder(*src, mixed).ok() && mixed_refused && check.different == std::vector<std::string>{"Media/car.zip"} &&
              !IsPackageInstalled(lm, name_a),
          "other releases: a folder with one file of each release refused (" + check.Summary() + ")");
    // a changed file in the second release's folder
    std::vector<uint8_t> changed = car_b;
    changed[300] ^= 0x10;
    write(folder_b / "Media" / "car.zip", changed);
    Layout lc;
    lc.paths.user = base / "user changed";
    check = {};
    const bool changed_refused = !InstallPackFolder(item_for(folder_b), lc, {}, &check, &e);
    Check(changed_refused && check.different == std::vector<std::string>{"Media/car.zip"} && !IsPackageInstalled(lc, name_a),
          "other releases: a changed file in the second release's folder refused (" + check.Summary() + ")");
    // a file at neither release's size: said against the row's own list
    write(folder_b / "Media" / "strings.zip", bytes(4000, 3));
    const PackFolderCheck q = QuickCheckPackFolder(*src, folder_b);
    Check(!q.ok() && q.different == std::vector<std::string>{"Media/strings.zip"},
          "other releases: a file at neither release's size is caught when scanning (" + q.Summary() + ")");
  }
  fs::remove_all(base, ec);
}

// A crafted package (MakeStfs) made like a real download's: the header 0xAD0E bytes (metadata version 2), the top hash
// table's SHA-1 in the volume descriptor, and the content id the SHA-1 of the header from 0x344 to the first block.
static std::vector<uint8_t> SealStfs(const std::vector<uint8_t>& p) {
  std::vector<uint8_t> out(p.begin(), p.begin() + 0x1000);
  out.resize(0xB000, 0);
  out.insert(out.end(), p.begin() + 0x1000, p.end());
  auto be32 = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> (24 - 8 * i));
  };
  be32(0x340, 0xAD0E);
  be32(0x348, 2);
  const Sha1Digest top = Sha1::Of(out.data() + 0xB000, 0x1000);  // under 170 blocks: one level-0 table, block 0
  std::memcpy(out.data() + 0x381, top.data(), 20);
  const Sha1Digest id = Sha1::Of(out.data() + 0x344, 0xB000 - 0x344);
  std::memcpy(out.data() + 0x32C, id.data(), 20);
  return out;
}

// Copies of a pack whose whole SHA-1 setup doesn't know but whose content is provably the row's: the content
// id the row's, the header from 0x344 hashing to it, the hash tree whole. Another signature, licence or magic:
// installed as the original; a byte of the header past 0x344, a data block (alone, or with its hash entry), another
// content id: refused. And one of the real downloads (data\dlc) with its signature and licences scrambled.
static void RelicensedTests(const fs::path& repo, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "relicensed";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  auto write = [](const fs::path& p, const std::vector<uint8_t>& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto bytes = [](size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 13 + (i >> 8));
    return v;
  };
  auto sha = [](const std::vector<uint8_t>& d) { return ToHex(Sha1::Of(d.data(), d.size())); };
  auto make = [&](uint8_t seed) {
    return SealStfs(MakeStfs({{"Media", true, 0xFFFF, {}}, {"a.bin", false, 0, bytes(9000, seed)},
                              {"b.bin", false, 0, bytes(3000, uint8_t(seed + 1))}},
                             kContentTypeMarketplace));
  };
  const std::vector<uint8_t> orig = make(1), other = make(7), listed = make(20);
  const std::string id = ToHex(orig.data() + 0x32C, 20, true), listed_id = ToHex(listed.data() + 0x32C, 20, true);
  // the row's own package: licence 0 (0x22C, 16 x 16 bytes) bits 1, flags 1, as the inventory's mask
  std::vector<uint8_t> licensed = orig;
  licensed[0x22C + 11] = 1;
  licensed[0x22C + 15] = 1;
  auto scramble = [](std::vector<uint8_t> p, size_t from, size_t to, uint8_t seed) {
    for (size_t i = from; i < to; ++i) p[i] = uint8_t(p[i] * 31 + seed + i);
    return p;
  };
  std::ofstream(base / "inventory.json", std::ios::binary | std::ios::trunc)
      << "{\"schema\": 1, \"sources\": [{\"id\": \"fm4.pack.97\", \"game\": \"fm4\", \"kind\": \"dlc\", \"display_name\": "
         "\"A Licensed Pack\", \"size\": " << licensed.size() << ", \"sha1\": \"" << sha(licensed) << "\", \"title_id\": "
         "\"4D530910\", \"content_type\": \"00000002\", \"content_id\": \"" << id << "4D\", \"file_name\": \"" << id
      << "4D\", \"offer\": 97, \"other_releases\": [{\"content_id\": \"" << listed_id << "4D\", \"sha1\": \"" << sha(listed)
      << "\"}], \"header\": {\"display_name\": \"\", \"license_mask\": 1}}]}";
  Inventory inv;
  std::string err;
  Check(LoadInventory(base / "inventory.json", inv, &err) && inv.Find("fm4.pack.97") && inv.Find("fm4.pack.97")->other_releases.size() == 1,
        "re-licensed: the test inventory " + err);
  const InventorySource* src = inv.Find("fm4.pack.97");
  if (!src) return;
  auto item_for = [&](const fs::path& package) {
    InstallItem it;
    it.kind = InstallItem::Kind::kPackage;
    it.source_id = src->id;
    it.display_name = src->display_name;
    it.package = package;
    it.size = src->size;
    it.install_name = src->file_name;
    it.sha1 = src->sha1;
    it.src = src;
    return it;
  };
  int n = 0;
  // installs `pkg` into a fresh user folder; the installed pack's folder, or empty with *e when refused
  auto install = [&](const std::vector<uint8_t>& pkg, std::string* e, bool zipped = false) {
    const fs::path dir = base / ("try" + std::to_string(++n));
    const fs::path file = dir / "in" / src->file_name;
    write(file, pkg);
    Layout l;
    l.paths.user = dir / "user";
    bool ok = false;
    if (zipped) {
      WriteZip(dir / "in.zip", {{"x/" + src->file_name, pkg, 0}}, false);
      std::vector<InstallItem> items{item_for(dir / "in.zip")};
      items[0].member = "x/" + src->file_name;
      std::atomic<bool> no{false};
      const bool prepared = PrepareInstall(items, e);
      const InstallOutcome o = prepared ? InstallPackages(items, l, no, {}) : InstallOutcome{};
      ok = prepared && o.status == InstallStatus::kDone;
      if (!ok && !o.error.empty()) *e = o.error;
    } else {
      ok = InstallPackage(item_for(file), l, {}, e);
    }
    return ok && IsPackageInstalled(l, src->file_name) ? ContentStore(l) : fs::path();
  };
  std::string e;
  const fs::path ref = install(licensed, &e);
  Check(!ref.empty(), "re-licensed: the row's own package installs (" + e + ")");
  auto same_as_ref = [&](const fs::path& store) {
    std::string why;
    return !store.empty() && SameTree(store / "00000002" / src->file_name, ref / "00000002" / src->file_name, &why) &&
           ReadAll(store / "Headers" / "00000002" / (src->file_name + ".header")) ==
               ReadAll(ref / "Headers" / "00000002" / (src->file_name + ".header"));
  };
  // another signature (0x004-0x22B), other licences (0x22C-0x32B), another magic: the same pack
  std::vector<uint8_t> relic = scramble(licensed, 0x4, 0x32C, 9);
  std::memcpy(relic.data(), "PIRS", 4);
  e.clear();
  Check(sha(relic) != sha(licensed) && same_as_ref(install(relic, &e)),
        "re-licensed: another signature, licences and magic installed as the original, files and header (" + e + ")");
  e.clear();
  Check(same_as_ref(install(relic, &e, true)), "re-licensed: the same from a zip (" + e + ")");
  // one byte of the header past 0x344 (its description): the content id no longer holds
  std::vector<uint8_t> hdr = relic;
  hdr[0x1000] ^= 1;
  e.clear();
  Check(install(hdr, &e).empty() && e.find("SHA-1 doesn't match") != std::string::npos,
        "re-licensed: a byte of the header past 0x344 changed: refused (" + e.substr(0, 60) + ")");
  e.clear();
  Check(install(hdr, &e, true).empty() && e.find("SHA-1 doesn't match") != std::string::npos,
        "re-licensed: the same in a zip: refused");
  // a data block changed: its block hash fails
  std::vector<uint8_t> blk = relic;
  blk[0xB000 + 0x2000 + 10] ^= 1;  // data block 1 (a.bin's first; block 0 the file table, the level-0 table before it)
  e.clear();
  Check(install(blk, &e).empty() && e.find("fails its SHA-1") != std::string::npos,
        "re-licensed: a changed data block refused (" + e.substr(0, 60) + ")");
  // a data block changed and its hash entry with it: the table no longer matches the header's top hash
  std::vector<uint8_t> tbl = blk;
  const Sha1Digest nb = Sha1::Of(tbl.data() + 0xB000 + 0x2000, 0x1000);
  std::memcpy(tbl.data() + 0xB000 + 1 * 0x18, nb.data(), 20);  // data block 1's entry in the level-0 table
  e.clear();
  Check(install(tbl, &e).empty() && e.find("top hash") != std::string::npos,
        "re-licensed: a changed block with its hash entry refused by the hash tree (" + e.substr(0, 70) + ")");
  // (one with the top hash and the content id redone too is another content id: refused next)
  e.clear();
  Check(install(scramble(other, 0x4, 0x32C, 3), &e).empty() && e.find("SHA-1 doesn't match") != std::string::npos,
        "re-licensed: another content id refused");
  e.clear();
  std::vector<uint8_t> listed_relic = scramble(listed, 0x4, 0x32C, 5);
  Check(!install(listed_relic, &e).empty(), "re-licensed: a re-licensed copy of a listed other release installed (" + e + ")");

  // A real download with its signature and licences scrambled and another magic: installed byte for byte as the
  // original (files and header). The Hyundai Veloster Bonus Pack, the smallest; read only, its copy in scratch.
  Inventory real;
  const fs::path hyundai = repo / "data" / "dlc" / "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
  if (fs::exists(hyundai, ec) && LoadInventory(repo / "content" / "inventory.json", real, &err)) {
    const InventorySource* s = real.Find("fm4.pack.28");
    std::vector<uint8_t> pkg = ReadAll(hyundai);
    std::vector<uint8_t> copy = scramble(pkg, 0x4, 0x32C, 11);
    std::memcpy(copy.data(), "PIRS", 4);
    write(base / "real" / "copy" / s->file_name, copy);
    pkg.clear();
    copy.clear();
    auto real_item = [&](const fs::path& p) {
      InstallItem it;
      it.kind = InstallItem::Kind::kPackage;
      it.source_id = s->id;
      it.display_name = s->display_name;
      it.package = p;
      it.size = s->size;
      it.install_name = s->file_name;
      it.sha1 = s->sha1;
      it.src = s;
      return it;
    };
    Layout la, lb;
    la.paths.user = base / "real" / "user original";
    lb.paths.user = base / "real" / "user copy";
    std::string ea, eb, why;
    const bool a = InstallPackage(real_item(hyundai), la, {}, &ea);
    const bool b = InstallPackage(real_item(base / "real" / "copy" / s->file_name), lb, {}, &eb);
    const fs::path ha = ContentStore(la) / "Headers" / "00000002" / (s->file_name + ".header");
    const fs::path hb = ContentStore(lb) / "Headers" / "00000002" / (s->file_name + ".header");
    Check(a && b && SameTree(ContentStore(la) / "00000002" / s->file_name, ContentStore(lb) / "00000002" / s->file_name, &why) &&
              ReadAll(ha) == ReadAll(hb) && !ReadAll(ha).empty(),
          "re-licensed: the Hyundai Veloster Bonus Pack with its signature, licences and magic changed installed byte for "
          "byte as the original (" + ea + eb + why + ")");
  } else {
    std::printf("skip  re-licensed: data\\dlc not here\n");
  }
  fs::remove_all(base, ec);
}

// Restoring an automatic save backup (save_restore.h): the backups folder as the game names it, the names
// listed (and those that aren't), the times in words, the current save copied to a before-restore folder first, the
// backup copied over the content root with nothing else touched or deleted, the restore undone from that copy, and a
// restore failing part-way put back as it was.
static void SaveRestoreTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "save restore";
  fs::remove_all(base, ec);
  auto put = [](const fs::path& p, const std::string& text) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
  };
  auto text_of = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::string("(none)");
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };

  // Where the game puts them.
  Check(SaveBackupsFolder(base / "root" / "user") == base / "root" / "backups", "restore: an install's backups folder");
  Check(SaveBackupsFolder(base / "data" / "user-test") == base / "data" / "backups" / "user-test",
        "restore: another content root's backups folder");

  // The names.
  SaveBackup b;
  Check(ParseSaveBackupName("auto-20261211-140501", &b) && !b.before_restore && b.year == 2026 && b.month == 12 &&
            b.day == 11 && b.hour == 14 && b.minute == 5 && b.second == 1,
        "restore: the game's backup name read");
  Check(ParseSaveBackupName("before-restore-20261211-140501", &b) && b.before_restore,
        "restore: Setup's before-restore name read");
  Check(ParseSaveBackupName("before-restore-20261211-140501-2", &b) && b.before_restore,
        "restore: a second before-restore in the same second read");
  bool none = true;
  for (const char* bad : {"auto-20261211-14050", "auto-20261211-140501x", "auto-20261311-140501", "auto-2026121a-140501",
                          "before-restore-20261211-140501.partial", "before-restore-20261211-140501-", "286-20261117",
                          "backup-hash.txt", "Auto-20261211-140501"}) {
    if (ParseSaveBackupName(bad, nullptr)) {
      none = false;
      std::printf("      read as a backup: %s\n", bad);
    }
  }
  Check(none, "restore: other names are not backups");

  // The times in words, against Friday 15:00 local time.
  std::tm noon = {};
  noon.tm_year = 2026 - 1900;
  noon.tm_mon = 11;
  noon.tm_mday = 11;
  noon.tm_hour = 15;
  noon.tm_isdst = -1;
  const std::time_t now = std::mktime(&noon);
  auto when = [&](const char* name) {
    SaveBackup w;
    ParseSaveBackupName(name, &w);
    return SaveBackupTimeText(w, now);
  };
  Check(when("auto-20261211-140501") == "Today 14:05", "restore: today's time: " + when("auto-20261211-140501"));
  Check(when("auto-20261210-091200") == "Yesterday 09:12", "restore: yesterday's: " + when("auto-20261210-091200"));
  Check(when("auto-20261208-214000") == "Tue 8 Dec 21:40", "restore: this year's: " + when("auto-20261208-214000"));
  // The expected text built from its parts (the year as a number).
  const std::string other_year = std::string("Sat 27 Dec ") + std::to_string(2025) + " 18:02";
  Check(when("auto-20251227-180200") == other_year, "restore: another year's: " + when("auto-20251227-180200"));

  // A data root: the profile's current save, another profile's, the installed content, and two of the game's backups.
  const fs::path root = base / "root", user = root / "user", backups = root / "backups";
  const fs::path save = fs::path("E000000000000001") / "4D530910" / "00000001" / "ForzaProfile";
  put(user / save / "ForzaProfile", "profile now");
  put(user / save / "PlayerDatabase", "database now");
  put(user / save / "Liveries" / "200.liv", "a livery made after the backup");
  put(user / "E000000000000001" / "4D530910" / "00000001" / "marketplace" / "tmpfile", "scratch");
  put(user / "achievements" / "E000000000000001.bin", "achievements now");
  put(user / "E000000000000002" / "4D530910" / "00000001" / "ForzaProfile" / "ForzaProfile", "another profile");
  put(user / "fm4_installed" / "pack.txt", "installed content");
  put(user / "E000000000000001" / "FFFE07D1" / "ProfileSettings", "another title of the profile");
  const fs::path older = backups / "auto-20261208-214000", chosen = backups / "auto-20261210-091200";
  put(older / save / "ForzaProfile", "profile older");
  put(chosen / save / "ForzaProfile", "profile then");
  put(chosen / save / "PlayerDatabase", "database then");
  put(chosen / save / "Liveries" / "100.liv", "a livery of then");
  put(chosen / "E000000000000001" / "4D530910" / "Headers" / "00000001" / "ForzaProfile.header", "header");
  put(chosen / "achievements" / "E000000000000001.bin", "achievements then");
  put(chosen / "backup-hash.txt", "0123456789ABCDEF\n");
  put(backups / "286-20261117" / "x.txt", "someone's own folder");
  fs::create_directories(backups / "auto-20261211-1405", ec);

  std::vector<SaveBackup> list = ListSaveBackups(user);
  Check(list.size() == 2 && list[0].name == "auto-20261210-091200" && list[1].name == "auto-20261208-214000" &&
            list[0].folder == chosen && list[0].profiles == std::vector<uint64_t>{0xE000000000000001ull},
        "restore: the game's backups listed, newest first, with their profile");
  Check(SaveBackupBytes(chosen) == std::string("profile then").size() + std::string("database then").size() +
                                      std::string("a livery of then").size() + std::string("header").size() +
                                      std::string("achievements then").size(),
        "restore: a backup's size (its fingerprint file not counted)");

  RestoreOutcome r = RestoreSaveBackup(user, chosen, now);
  const fs::path undo = backups / "before-restore-20261211-150000";
  Check(r.ok && !r.changed && r.undo == undo && r.files == 5 && r.removed == 1,
        "restore: restored, " + std::to_string(r.files) + " files, " + std::to_string(r.removed) + " removed " + r.error);
  Check(text_of(undo / save / "ForzaProfile") == "profile now" && text_of(undo / save / "PlayerDatabase") == "database now" &&
            text_of(undo / save / "Liveries" / "200.liv") == "a livery made after the backup" &&
            text_of(undo / "achievements" / "E000000000000001.bin") == "achievements now",
        "restore: the current save copied to the before-restore folder first");
  Check(!fs::exists(undo / "E000000000000001" / "4D530910" / "00000001" / "marketplace" / "tmpfile", ec) &&
            !fs::exists(undo / "E000000000000002", ec) && !fs::exists(undo / "fm4_installed", ec) &&
            !fs::exists(backups / "before-restore-20261211-150000.partial", ec),
        "restore: only the backup's trees in it, without the scratch file, its staging name gone");
  Check(text_of(user / save / "ForzaProfile") == "profile then" && text_of(user / save / "PlayerDatabase") == "database then" &&
            text_of(user / save / "Liveries" / "100.liv") == "a livery of then" &&
            text_of(user / "E000000000000001" / "4D530910" / "Headers" / "00000001" / "ForzaProfile.header") == "header" &&
            text_of(user / "achievements" / "E000000000000001.bin") == "achievements then",
        "restore: the backup's files over the content root");
  Check(!fs::exists(user / save / "Liveries" / "200.liv", ec), "restore: a file the backup doesn't have removed");
  Check(text_of(user / "E000000000000001" / "FFFE07D1" / "ProfileSettings") == "another title of the profile" &&
            text_of(user / "E000000000000001" / "4D530910" / "00000001" / "marketplace" / "tmpfile") == "scratch" &&
            text_of(user / "E000000000000002" / "4D530910" / "00000001" / "ForzaProfile" / "ForzaProfile") ==
                "another profile" &&
            text_of(user / "fm4_installed" / "pack.txt") == "installed content" && !fs::exists(user / "backup-hash.txt", ec),
        "restore: nothing outside the backup's trees changed or deleted, the scratch file kept");
  Check(text_of(chosen / save / "ForzaProfile") == "profile then" && text_of(chosen / "backup-hash.txt") == "0123456789ABCDEF\n",
        "restore: the backup itself unchanged");
  list = ListSaveBackups(user);
  Check(list.size() == 3 && list[0].name == "before-restore-20261211-150000" && list[0].before_restore,
        "restore: the before-restore copy listed first");

  // Undone: the before-restore copy restored (and a second copy made, named apart in the same second).
  r = RestoreSaveBackup(user, undo, now);
  Check(r.ok && r.undo == backups / "before-restore-20261211-150000-2", "restore: undone " + r.error);
  Check(text_of(user / save / "ForzaProfile") == "profile now" && text_of(user / save / "PlayerDatabase") == "database now" &&
            text_of(user / "achievements" / "E000000000000001.bin") == "achievements now" &&
            text_of(r.undo / save / "ForzaProfile") == "profile then" &&
            text_of(user / save / "Liveries" / "200.liv") == "a livery made after the backup" &&
            !fs::exists(user / save / "Liveries" / "100.liv", ec) &&
            !fs::exists(user / "E000000000000001" / "4D530910" / "Headers", ec) &&
            text_of(user / "E000000000000001" / "4D530910" / "00000001" / "marketplace" / "tmpfile") == "scratch",
        "restore: the save back as it was before the restore (its removed file back, the restore's own gone)");

  // A restore failing part-way: achievements (copied last) can't be written; the profile's files, already copied, go
  // back, the files its exact copy removed come back and the file the restore added is removed.
  const fs::path broken = backups / "auto-20261211-120000";
  put(broken / save / "ForzaProfile", "profile broken");
  put(broken / save / "Liveries" / "300.liv", "only in the broken backup");
  put(broken / "achievements" / "blocked", "can't land: a folder is in the way");
  fs::create_directories(user / "achievements" / "blocked", ec);
  r = RestoreSaveBackup(user, broken, now + 60);
  Check(!r.ok && !r.changed && !r.error.empty() && !r.undo.empty(), "restore: a failed restore said (" + r.error + ")");
  Check(text_of(user / save / "ForzaProfile") == "profile now" && !fs::exists(user / save / "Liveries" / "300.liv", ec) &&
            text_of(user / save / "PlayerDatabase") == "database now" &&
            text_of(user / save / "Liveries" / "200.liv") == "a livery made after the backup" &&
            text_of(user / "achievements" / "E000000000000001.bin") == "achievements now" &&
            fs::is_directory(user / "achievements" / "blocked", ec),
        "restore: a failed restore put back as it was");
  Check(text_of(r.undo / save / "ForzaProfile") == "profile now", "restore: its before-restore copy kept");

  // A backup with no saves in it: refused, nothing made.
  fs::create_directories(backups / "auto-20261211-130000", ec);
  put(backups / "auto-20261211-130000" / "backup-hash.txt", "x");
  const size_t before = ListSaveBackups(user).size();
  r = RestoreSaveBackup(user, backups / "auto-20261211-130000", now + 120);
  Check(!r.ok && r.undo.empty() && ListSaveBackups(user).size() == before, "restore: a backup with no saves refused");
  fs::remove_all(base, ec);
}

// Xenia's save folders (save360.h): older Xenia's layout with no profile folder and newer Xenia's
// per-profile one, found from every folder level and from the .header or a file of the save; folders that are no
// save refused; the import copies the files under the right profile id.
static void XeniaSaveTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "xenia saves";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& p, const std::vector<uint8_t>& d) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto bytes_of = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
  auto cmss = [](size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = uint8_t(seed + i * 13);
    std::memcpy(v.data(), "cmss", 4);
    return v;
  };
  // Xenia's XCONTENT_AGGREGATE_DATA: display name UTF-16BE at 0x08, file name 0x108, XUID 0x138, title 0x140.
  auto header = [](const std::string& shown, uint64_t xuid, uint32_t title) {
    std::vector<uint8_t> h(0x148, 0);
    h[3] = 1;
    h[7] = 1;
    for (size_t i = 0; i < shown.size(); ++i) h[8 + 2 * i + 1] = uint8_t(shown[i]);
    std::memcpy(h.data() + 0x108, "ForzaProfile", 12);
    for (int i = 0; i < 8; ++i) h[0x138 + i] = uint8_t(xuid >> (56 - 8 * i));
    for (int i = 0; i < 4; ++i) h[0x140 + i] = uint8_t(title >> (24 - 8 * i));
    return h;
  };
  const std::vector<uint8_t> profile = cmss(2000, 1), db = cmss(5000, 2), thumb = bytes_of("thumbnail");
  // A save under <title>: its folder, its files and (shown non-empty or xuid / title set) its header.
  auto make_save = [&](const fs::path& title, const std::string& shown, uint64_t xuid, uint32_t title_id,
                       bool with_header = true) {
    const fs::path dir = title / "00000001" / "ForzaProfile";
    write(dir / "ForzaProfile", profile);
    write(dir / "PlayerDatabase", db);
    write(dir / "GameplayLog", cmss(64, 3));
    write(dir / "Thumbnails" / "Thumbnail_1.xdc", thumb);
    if (with_header) write(title / "Headers" / "00000001" / "ForzaProfile.header", header(shown, xuid, title_id));
    return dir;
  };
  Inventory none;
  // The saves a scan of one pick finds.
  auto saves_of = [&](const fs::path& pick) {
    ScanResult scan;
    ScanPaths({pick}, none, scan, nullptr, {});
    std::vector<FoundFile> out;
    for (const FoundFile& f : scan.files) {
      if (f.kind == FoundKind::kSave) out.push_back(f);
    }
    return out;
  };
  auto same = [](const fs::path& a, const fs::path& b) {
    std::error_code e;
    return fs::equivalent(a, b, e);
  };

  // Older Xenia: <content>\4D530910\..., the header's display name "User", XUID 0, title FFFFFFFF.
  const fs::path old_root = base / "old xenia";
  const fs::path old_title = old_root / "content" / "4D530910";
  const fs::path old_dir = make_save(old_title, "User", 0, 0xFFFFFFFFu);
  write(old_title / "00000001" / "ghosts" / "ghost_1_0" / "time_ghost", cmss(100, 4));  // another save: not this one
  write(old_title / "Headers" / "00000001" / "ghosts.header", header("User", 0, 0xFFFFFFFFu));
  bool old_ok = true;
  std::string old_bad;
  for (const fs::path& pick : {old_root, old_root / "content", old_title, old_title / "00000001", old_dir,
                               old_title / "Headers" / "00000001" / "ForzaProfile.header", old_dir / "ForzaProfile",
                               old_dir / "PlayerDatabase"}) {
    const std::vector<FoundFile> s = saves_of(pick);
    const bool one = s.size() == 1 && s[0].unpacked && same(s[0].path, old_dir) &&
                     s[0].info.profile_id == kDefaultXuid && s[0].info.display_name.empty() &&
                     s[0].size == profile.size() + db.size() + 64 + thumb.size();
    if (!one && old_bad.empty()) old_bad = PathToUtf8(pick);
    old_ok = old_ok && one;
  }
  Check(old_ok, "xenia, older layout: the save found from each level, the default profile's id, no name" +
                    (old_bad.empty() ? std::string() : " (failed: " + old_bad + ")"));

  // Newer Xenia: <content>\<XUID>\4D530910\..., two profiles; the header's XUID 0, the gamertag in it.
  const fs::path new_content = base / "new xenia" / "content";
  const fs::path new_title = new_content / "E00001234567ABCD" / "4D530910";
  const fs::path new_dir = make_save(new_title, "Racer One", 0, kTitleFm4);
  const fs::path other_dir = make_save(new_content / "E0000FEDCBA98765" / "4D530910", "Racer Two", 0, kTitleFm4);
  bool new_ok = true;
  std::string new_bad;
  for (const fs::path& pick : {new_content / "E00001234567ABCD", new_title, new_title / "00000001", new_dir,
                               new_title / "Headers" / "00000001" / "ForzaProfile.header"}) {
    const std::vector<FoundFile> s = saves_of(pick);
    const bool one = s.size() == 1 && same(s[0].path, new_dir) && s[0].info.profile_id == 0xE00001234567ABCDull &&
                     s[0].info.display_name == "Racer One";
    if (!one && new_bad.empty()) new_bad = PathToUtf8(pick);
    new_ok = new_ok && one;
  }
  const std::vector<FoundFile> both = saves_of(new_content);
  const bool both_ok = both.size() == 2 && std::any_of(both.begin(), both.end(), [&](const FoundFile& f) {
                         return same(f.path, other_dir) && f.info.profile_id == 0xE0000FEDCBA98765ull &&
                                f.info.display_name == "Racer Two";
                       });
  Check(new_ok && both_ok, "xenia, per-profile layout: the XUID from the path, the gamertag from the header; "
                           "the content folder finds both profiles" +
                               (new_bad.empty() ? std::string() : " (failed: " + new_bad + ")"));

  // The XUID from the header when the path has none; a save with no header: the default profile's.
  {
    const fs::path t = base / "header xuid" / "4D530910";
    const fs::path d = make_save(t, "", 0xE000000000000777ull, kTitleFm4);
    const fs::path t2 = base / "no header" / "4D530910";
    const fs::path d2 = make_save(t2, "", 0, 0, false);
    SaveInfo a, b;
    std::string e1, e2;
    Check(InspectSave(d, a, &e1) && a.xuid == 0xE000000000000777ull && a.gamertag.empty() && a.unpacked &&
              a.name == "ForzaProfile" && InspectSave(d2, b, &e2) && b.xuid == kDefaultXuid,
          "xenia: the XUID from the header, else the default profile's (" + e1 + e2 + ")");
  }

  // Not saves: a PlayerDatabase missing, a ForzaProfile that isn't a save file, another game's title folder or
  // header, a .header without its folder, an empty folder; a 360 save package named ForzaProfile stays a package.
  {
    const fs::path a = base / "bad" / "no db" / "4D530910" / "00000001" / "ForzaProfile";
    write(a / "ForzaProfile", profile);
    const fs::path b = base / "bad" / "not cmss" / "4D530910" / "00000001" / "ForzaProfile";
    write(b / "ForzaProfile", bytes_of("CON something else entirely"));
    write(b / "PlayerDatabase", db);
    const fs::path fm3 = base / "bad" / "fm3" / "4D5308AB";
    const fs::path c = make_save(fm3, "User", 0, 0xFFFFFFFFu);
    const fs::path ht = base / "bad" / "header title" / "Save";
    const fs::path d = make_save(ht, "User", 0, 0x4D5308ABu);
    const fs::path lone = base / "bad" / "lone header" / "4D530910" / "Headers" / "00000001" / "ForzaProfile.header";
    write(lone, header("User", 0, kTitleFm4));
    fs::create_directories(base / "bad" / "empty", ec);
    const fs::path stfs = base / "bad" / "360" / "4D530910" / "00000001" / "ForzaProfile";
    write(stfs, MakeStfs({{"ForzaProfile", false, 0xFFFF, bytes_of("profile")}, {"PlayerDatabase", false, 0xFFFF, bytes_of("db")}},
                         kContentTypeSavedGame, 0xE000000000000ABCull));
    write(stfs.parent_path() / "PlayerDatabase", db);  // a loose file beside the package
    SaveInfo si;
    std::string e1, e2, e3, e4;
    const bool refused = !InspectSave(a, si, &e1) && e1.find("PlayerDatabase") != std::string::npos &&
                         !InspectSave(b, si, &e2) && !InspectSave(c, si, &e3) && e3.find("4D5308AB") != std::string::npos &&
                         !InspectSave(d, si, &e4) && e4.find("4D5308AB") != std::string::npos;
    const bool none_found = saves_of(base / "bad" / "no db").empty() && saves_of(base / "bad" / "not cmss").empty() &&
                            saves_of(fm3).empty() && saves_of(base / "bad" / "header title").empty() &&
                            saves_of(lone).empty() && saves_of(base / "bad" / "empty").empty() &&
                            XeniaSaveFolder(lone).empty() && XeniaSaveFolder(base / "bad" / "missing").empty();
    const std::vector<FoundFile> pkg = saves_of(stfs);
    const bool package_kept = pkg.size() == 1 && !pkg[0].unpacked && same(pkg[0].path, stfs) &&
                              pkg[0].info.profile_id == 0xE000000000000ABCull && XeniaSaveFolder(stfs).empty();
    Check(refused && none_found && package_kept,
          "xenia: folders that are no FM4 save refused (" + e1 + "; " + e2 + "; " + e3 + "; " + e4 +
              "); a 360 package stays a package");
  }

  // The import: the files copied under the save's profile id, the header with the name given, the marker.
  {
    Layout lay;
    lay.paths.user = base / "store";
    SaveInfo s;
    std::string err;
    bool ok = InspectSave(old_dir, s, &err);
    s.gamertag = "Typed Name";  // the name the player typed for a save without one (setup's SaveNameField)
    ok = ok && ImportSave(s, lay, &err);
    const fs::path to = lay.paths.user / "B13EBABEBABEBABE" / "4D530910" / "00000001" / "ForzaProfile";
    const auto profiles = SavedProfiles(lay);
    std::ifstream marker(lay.paths.user / "B13EBABEBABEBABE" / "4D530910" / "FM4ever-imported.txt");
    std::string mark;
    std::getline(marker, mark);
    marker.close();
    Check(ok && same(SaveFolder(lay, s), to) && ReadAll(to / "ForzaProfile") == profile && ReadAll(to / "PlayerDatabase") == db &&
              ReadAll(to / "Thumbnails" / "Thumbnail_1.xdc") == thumb && !fs::exists(to.parent_path() / "ghosts", ec) &&
              profiles.size() == 1 && profiles[0].first == kDefaultXuid && profiles[0].second == "Typed Name" &&
              mark.find("Xenia") != std::string::npos && ReadAll(old_dir / "ForzaProfile") == profile,
          "xenia: imported under B13EBABEBABEBABE with the typed name, the source untouched (" + err + ")");
    std::string again;
    Check(!ImportSave(s, lay, &again) && ReadAll(to / "ForzaProfile") == profile, "xenia: never imported over a save (" + again + ")");
    SaveInfo n;
    Check(InspectSave(new_dir, n, &err) && ImportSave(n, lay, &err) &&
              ReadAll(lay.paths.user / "E00001234567ABCD" / "4D530910" / "00000001" / "ForzaProfile" / "PlayerDatabase") == db &&
              SavedProfiles(lay).size() == 2,
          "xenia: a per-profile save imported under its own XUID (" + err + ")");
  }
  fs::remove_all(base, ec);
}

// The code generator as setup runs it: PrepareCodegen's manifest and command, in work/fm4, with the
// runtime beside the kit on the library path. Returns the exit code (-1: didn't start).
static int RunSetupCodegen(const GameBuildKit& kit, const fs::path& game, const fs::path& work, bool with_update,
                           bool ignore_stamp, std::string* why) {
  std::vector<std::string> cmd;
  if (!PrepareCodegen(kit, game, work, &cmd, why, with_update)) return -1;
  if (!ignore_stamp) cmd.erase(std::remove(cmd.begin(), cmd.end(), "--ignore-stamp"), cmd.end());
#ifdef _WIN32
  const char* const search = "PATH+";
#else
  const char* const search = "LD_LIBRARY_PATH+";
#endif
  Process p;
  if (!p.Start(cmd, work / "fm4", work / "codegen.log", {{search, PathToUtf8(kit.root.parent_path())}}, why)) return -1;
  return p.Wait();
}

static std::string FileText(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// --measure game-code: one install's game code built as setup's RunGameCodeBuild builds it (the generator
// only when CodegenKey changed, the image sizes, the compile and link, the check against expected.json), with its
// clean retry; nothing is put in the install's bin\. Prints each run and the result. 0: the tested DLLs.
static int MeasureGameCode(const fs::path& install, const fs::path& game) {
  const GameBuildKit kit = FindGameBuildKit(install);
  if (!kit.ok()) {
    std::printf("no game-build kit: %s missing\n", kit.missing.c_str());
    return 2;
  }
  const fs::path work = GameBuildWork(install);
  const bool with_update = fs::exists(game / "default.xexp");
  auto since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
  };
  auto run = [&](bool from_start) {
    const auto t0 = std::chrono::steady_clock::now();
    std::printf("run %d%s\n", from_start ? 2 : 1, from_start ? " (from the start)" : "");
    std::error_code ec;
    fs::create_directories(work, ec);
    const std::string key = CodegenKey(kit, game);
    std::string old_key;
    {
      std::ifstream in(work / "codegen.key", std::ios::binary);
      std::getline(in, old_key);
    }
    std::string why;
    if (old_key == key && fs::exists(work / "fm4" / "generated" / "default" / "sources.cmake", ec)) {
      std::printf("  generator: not run (its key is unchanged)\n");
    } else {
      fs::remove(work / "codegen.key", ec);
      const int code = RunSetupCodegen(kit, game, work, with_update, true, &why);
      const std::string log = FileText(work / "codegen.log");
      const size_t at = log.find("Codegen summary");
      std::printf("  generator: exit %d, %.0f s, %s %s\n", code, since(t0),
                  at == std::string::npos ? "no summary" : log.substr(at, log.find('\n', at) - at).c_str(), why.c_str());
      if (code != 0) return GameCodeRunEnd::kFailed;
      std::ofstream(work / "codegen.key", std::ios::binary | std::ios::trunc) << key << "\n";
    }
    if (!NormalizeGeneratedImageSizes(work / "fm4" / "generated", &why)) {
      std::printf("  image sizes: %s\n", why.c_str());
      return GameCodeRunEnd::kFailed;
    }
    const GameBuildInputs inputs = SetupBuildInputs(kit, work);
    const GameBuildPlan plan = PlanGameBuild(inputs);
    if (!plan.error.empty()) {
      std::printf("  plan: %s\n", plan.error.c_str());
      return GameCodeRunEnd::kFailed;
    }
    std::atomic<bool> cancel{false};
    const int jobs = GameBuildJobs();
    const GameBuildOutcome out = RunGameBuild(plan, work, jobs, cancel, nullptr, 0.2e6, nullptr);
    std::printf("  compiled and linked: %zu compiled, %zu kept, %zu linked, %d at a time, %.0f s since the run started\n",
                out.compiled, out.reused, out.linked, jobs, since(t0));
    if (!out.ok) {
      std::printf("  %s\n%s\n", out.error.c_str(), out.details.c_str());
      return GameCodeRunEnd::kFailed;
    }
    std::map<std::string, std::string> expected;
    if (!ReadExpectedHashes(kit.expected, inputs.level, expected, &why)) {
      std::printf("  expected.json: %s\n", why.c_str());
      return GameCodeRunEnd::kFailed;
    }
    const std::vector<std::string> bad = HashMismatches(work, expected);
    for (const GameModule& m : kGameModules) {
      const std::string f = m.dll;
      std::printf("  %s %s %s\n", CpuLevelName(inputs.level), f.c_str(),
                  std::find(bad.begin(), bad.end(), f) == bad.end() ? ("= expected " + expected[f].substr(0, 16)).c_str()
                                                                    : ("built " + Sha256File(work / f).substr(0, 16) +
                                                                       ", expected " + expected[f].substr(0, 16)).c_str());
    }
    return bad.empty() ? GameCodeRunEnd::kDone : GameCodeRunEnd::kNotTested;
  };
  const GameCodeRunEnd end = RunGameCodeWithCleanRetry(GameBuildWorkHasFiles(work), run, [&] {
    std::string why;
    std::printf("not the tested build: emptying %s and recompiling once from the start\n", PathToUtf8(work).c_str());
    if (!EmptyGameBuildWork(work, &why)) std::printf("  %s (recompiling anyway)\n", why.c_str());
  });
  std::printf("%s\n", end == GameCodeRunEnd::kDone ? "the tested game code" : end == GameCodeRunEnd::kNotTested
                                                                                   ? "NOT the tested game code"
                                                                                   : "FAILED");
  return end == GameCodeRunEnd::kDone ? 0 : 1;
}

// The generator always writes every module (--ignore-stamp), so a generated source left from an earlier
// version is written again; a build whose DLLs are not the tested ones is recompiled once more from an emptied work
// folder, once only, and only that folder is emptied.
static void GameCodeRetryTests(const fs::path& repo, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "game code retry";
  fs::remove_all(base, ec);
  const fs::path install = base / "FM4ever";
  const fs::path work = GameBuildWork(install);

  // The safety net's rule, with made-up runs.
  {
    struct Case {
      const char* what;
      bool had_files;
      std::vector<GameCodeRunEnd> ends;  // what each run returns, in turn
      int runs, empties;
      GameCodeRunEnd result;
    };
    using E = GameCodeRunEnd;
    const Case cases[] = {
        {"tested at once: one run", true, {E::kDone}, 1, 0, E::kDone},
        {"another failure: no retry", true, {E::kFailed}, 1, 0, E::kFailed},
        {"not tested, then tested: one clean retry", true, {E::kNotTested, E::kDone}, 2, 1, E::kDone},
        {"not tested twice: exactly one clean retry, then the error", true, {E::kNotTested, E::kNotTested, E::kDone}, 2, 1,
         E::kNotTested},
        {"not tested, then another failure: that failure", true, {E::kNotTested, E::kFailed}, 2, 1, E::kFailed},
        {"not tested from an empty work folder: no retry (the same build again)", false, {E::kNotTested, E::kDone}, 1, 0,
         E::kNotTested},
    };
    for (const Case& c : cases) {
      int runs = 0, empties = 0;
      bool order_ok = true;
      const E end = RunGameCodeWithCleanRetry(
          c.had_files,
          [&](bool from_start) {
            order_ok = order_ok && from_start == (runs == 1) && empties == runs;
            return c.ends[size_t(runs++)];
          },
          [&] { ++empties; });
      Check(end == c.result && runs == c.runs && empties == c.empties && order_ok,
            std::string("game code retry: ") + c.what + " (" + std::to_string(runs) + " runs, " +
                std::to_string(empties) + " emptied)");
    }
  }

  // Emptying the work folder: its files and folders go, the rest of the install stays; another folder is refused.
  {
    fs::create_directories(work / "fm4" / "generated" / "xmediafacade_default", ec);
    fs::create_directories(install / "user" / "Content", ec);
    fs::create_directories(install / "bin", ec);
    const auto bin = std::ios::binary;
    std::ofstream(work / "fm4" / "generated" / "xmediafacade_default" / "fm4_recomp.0.cpp", bin) << "// old\n";
    std::ofstream(work / "codegen.key", bin) << "key\n";
    std::ofstream(install / "gamebuild" / "expected.json", bin) << "{}\n";
    std::ofstream(install / "user" / "Content" / "save.bin", bin) << "save";
    std::ofstream(install / "bin" / "fm4_game.dll", bin) << "dll";
    std::ofstream(install / "fm4.user.toml", bin) << "[x]\n";
    const bool had = GameBuildWorkHasFiles(work);
    std::string why, why2;
    const bool emptied = EmptyGameBuildWork(work, &why);
    const bool refused = !EmptyGameBuildWork(install / "user", &why2) && fs::exists(install / "user" / "Content" / "save.bin", ec);
    Check(had && emptied && fs::is_directory(work, ec) && fs::is_empty(work, ec) && !GameBuildWorkHasFiles(work) &&
              FileText(install / "gamebuild" / "expected.json") == "{}\n" &&
              FileText(install / "user" / "Content" / "save.bin") == "save" && FileText(install / "bin" / "fm4_game.dll") == "dll" &&
              FileText(install / "fm4.user.toml") == "[x]\n" && refused,
          "game code retry: the work folder emptied, the install's saves, settings, game code and kit kept; another "
          "folder refused (" + why + why2 + ")");
  }

  // The real code generator on a stale source: the development build's kit (out\fm4\gamebuild) and data\extracted\disc1,
  // both read only. A facade's generated file is made stale with its stamp left as it was (what an older partition
  // left on the Steam Deck); the generator as before (no --ignore-stamp) keeps it, setup's command writes it again and
  // leaves the files whose text is the same untouched.
  const fs::path disc1 = repo / "data" / "extracted" / "disc1";
  const GameBuildKit kit = FindGameBuildKit(repo / "out" / "fm4");
  if (!kit.ok() || !fs::exists(disc1 / "default.xexp", ec)) {
    std::printf("skip  the code generator on a stale source (no out\\fm4\\gamebuild or data\\extracted\\disc1)\n");
  } else {
    fs::remove_all(work, ec);
    std::string why;
    const auto t0 = std::chrono::steady_clock::now();
    const int first = RunSetupCodegen(kit, disc1, work, true, true, &why);
    const fs::path facade = work / "fm4" / "generated" / "xmediafacade_default";
    const fs::path main_dir = work / "fm4" / "generated" / "default";
    auto first_cpp = [&](const fs::path& dir) {
      fs::path best;
      for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".cpp" && (best.empty() || it->path() < best)) best = it->path();
      }
      return best;
    };
    const fs::path stale = first_cpp(facade), other = first_cpp(main_dir);
    const std::string fresh_text = stale.empty() ? std::string() : FileText(stale);
    std::ofstream(stale, std::ios::binary | std::ios::trunc) << "// left by an earlier version\n" << fresh_text;
    const auto other_time = fs::last_write_time(other, ec);
    const int old_way = RunSetupCodegen(kit, disc1, work, true, false, &why);
    const bool kept_stale = FileText(stale) != fresh_text;
    const bool old_skipped = FileText(work / "codegen.log").find("3 module(s) up to date") != std::string::npos;
    const int setup_way = RunSetupCodegen(kit, disc1, work, true, true, &why);
    const std::string log = FileText(work / "codegen.log");
    const size_t at = log.find("Codegen summary");
    const std::string summary = at == std::string::npos ? std::string("no summary") : log.substr(at, log.find('\n', at) - at);
    const bool rewritten = !fresh_text.empty() && FileText(stale) == fresh_text;
    const bool others_untouched = !other.empty() && fs::last_write_time(other, ec) == other_time;
    Check(first == 0 && old_way == 0 && setup_way == 0 && !stale.empty() && kept_stale && old_skipped && rewritten &&
              others_untouched && summary.find("0 module(s) up to date") != std::string::npos,
          "game code: a stale facade source kept by the generator's stamp, written again by setup's command (" +
              PathToUtf8(stale.filename()) + "; " + summary + "; " +
              std::to_string(int(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count())) +
              " s) " + why);
  }
  fs::remove_all(base, ec);
}

// (GitHub issue 46): Forza Horizon's October Car Pack holds the LCE: Day1 DLC Pack's cars. The ports take either
// (their other_sources); setup shows one row for the pair, found where either is (the LCE pack's own file first), plans
// the cars from it, and hands the converter each package as itself. Made-up scan results and packages only.
static void PackCopyRowTests(const Inventory& inv, const fs::path& scratch) {
  const std::string lce = "fh1.dlc.38776c61", oct = "fh1.dlc.b75175be";
  const InventorySource* lce_row = inv.Find(lce);
  const InventorySource* oct_row = inv.Find(oct);
  Check(lce_row && oct_row, "pack pair: both Horizon rows in the inventory");
  if (!lce_row || !oct_row) return;
  int with_other = 0;
  std::vector<const InventoryPort*> mine;
  for (const InventoryPort& p : inv.ports) {
    with_other += !p.other_sources.empty();
    if (p.source == lce) mine.push_back(&p);
  }
  Check(mine.size() == 9 && with_other == 9 &&
            std::all_of(mine.begin(), mine.end(), [&](const InventoryPort* p) { return p->other_sources == std::vector<std::string>{oct}; }),
        "pack pair: the LCE pack's 9 ports name the October pack as their other source (no other port names one)");
  Check(lce_row->other_rows == std::vector<std::string>{oct} && oct_row->other_rows.empty() && IsPortSourceRow(*lce_row) &&
            !IsPortSourceRow(*oct_row),
        "pack pair: one row: the LCE pack's, with the October pack as its other row (no row of its own)");
  Check(inv.RowName(*lce_row) == "October Car Pack or LCE: Day1 DLC Pack" && inv.RowName(*oct_row) == "October Car Pack",
        "pack pair: the row's name: " + inv.RowName(*lce_row));

  std::error_code ec;
  const fs::path base = scratch / "pack-copy-rows";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  Layout l;
  l.paths.game = base / "game";
  l.paths.update = base / "update";
  l.paths.user = base / "user";
  auto found = [&](std::initializer_list<std::string> ids) {
    ScanResult r;
    for (const std::string& id : ids) {
      FoundFile f;
      f.source_id = id;
      f.kind = FoundKind::kKnownPackage;
      f.path = base / "found" / id;
      r.files.push_back(f);
    }
    return r;
  };
  // the cars the plan can take with nothing of FM4's installed: those on by default that need no FM4 pack
  std::set<std::string> ready;
  for (const InventoryPort* p : mine) {
    if (p->install_default && p->bank_needs.empty()) ready.insert(p->media);
  }
  auto planned = [&](const ContentState& st, const std::set<std::string>& unticked) {
    std::set<std::string> cars;
    for (const InventoryPort* p : PlanConversion(inv, st, unticked).cars) {
      if (p->source == lce) cars.insert(p->media);
    }
    return cars;
  };
  auto json_has = [&](const ContentState& st, const std::string& id) {
    const std::string j = ConvertSourcesJson(inv, st, l, PlanConversion(inv, st, {}));
    size_t n = 0;
    for (size_t at = j.find("\"" + id + "\""); at != std::string::npos; at = j.find("\"" + id + "\"", at + 1)) ++n;
    return n;
  };
  {
    // the on / off split is the inventory's (put the five LCE cars back on, 9 and 0)
    const int on = int(std::count_if(mine.begin(), mine.end(), [](const InventoryPort* p) { return p->install_default; }));
    const int off = int(mine.size()) - on;
    const ContentState st = ComputeState(inv, l, found({"fh1.disc", oct}));
    const SourceState* row = st.Find(lce);
    Check(row && row->light == Light::kFound && row->found_as == oct && row->found == base / "found" / oct &&
              row->ports_default == on && row->ports_off == off,
          "pack pair: the October pack alone: the row Found (as the October pack), " + std::to_string(on) +
              " cars on by default, " + std::to_string(off) + " off (" +
              (row ? std::to_string(row->ports_default) + " / " + std::to_string(row->ports_off) : std::string("no row")) + ")");
    Check(!ready.empty() && planned(st, {}) == ready, "pack pair: the October pack alone: its cars planned (" +
                                                         std::to_string(ready.size()) + " ready with no FM4 pack)");
    Check(planned(st, {lce}).empty(), "pack pair: the row unticked: none of them planned");
    Check(json_has(st, oct) == 1 && json_has(st, lce) == 0, "pack pair: the converter gets the October pack as itself, once");
  }
  {
    const ContentState st = ComputeState(inv, l, found({"fh1.disc", lce, oct}));
    const SourceState* row = st.Find(lce);
    Check(row && row->light == Light::kFound && row->found_as.empty() && row->found == base / "found" / lce && planned(st, {}) == ready,
          "pack pair: both packs: the row is the LCE pack's own file, its cars planned");
    Check(json_has(st, oct) == 1 && json_has(st, lce) == 1, "pack pair: both packs: the converter gets both, each as itself");
  }
  {
    const ContentState st = ComputeState(inv, l, found({"fh1.disc", lce}));
    const SourceState* row = st.Find(lce);
    Check(row && row->light == Light::kFound && row->found_as.empty() && planned(st, {}) == ready && json_has(st, oct) == 0,
          "pack pair: the LCE pack alone: as before");
  }
  {
    const ContentState st = ComputeState(inv, l, found({"fh1.disc"}));
    const SourceState* row = st.Find(lce);
    Check(row && row->light == Light::kNotProvided && row->found.empty() && planned(st, {}).empty(),
          "pack pair: neither pack: Not provided, nothing planned");
  }
  // installed from either: the row Installed with neither pack there (each at the inventory's rev)
  std::map<std::string, int> revs;
  for (const InventoryPort* p : mine) {
    if (ready.count(p->media)) revs[p->package] = p->rev;
  }
  std::string rerr;
  Check(RecordInstalled(PortsRecordPath(l), revs, {}, {}, &rerr), "pack pair: the record written " + rerr);
  for (const InventoryPort* p : mine) {
    if (!ready.count(p->media)) continue;
    const fs::path pkg = ContentStore(l) / "00000002" / p->package;
    fs::create_directories(pkg / "Media" / "DLCZips", ec);
    fs::create_directories(ContentStore(l) / "Headers" / "00000002", ec);
    std::ofstream(ContentStore(l) / "Headers" / "00000002" / (p->package + ".header")) << "h";
    WriteZip(pkg / "Media" / "DLCZips" / "40_pri_65.zip", {{"media/cars/" + p->media + "/car.carbin", {1}, 0}}, false);
  }
  {
    const ContentState st = ComputeState(inv, l, found({"fh1.disc"}));
    const SourceState* row = st.Find(lce);
    Check(row && row->light == Light::kInstalled && row->ports_installed == int(ready.size()) && planned(st, {}).empty(),
          "pack pair: its cars installed, neither pack there: Installed");
  }
  fs::remove_all(base, ec);
}

// A made-up title update patch (.xexp): XEX2 with only a delta patch descriptor (0x000005FF: size, target
// version, source version) and the security info's game regions.
static std::vector<uint8_t> FakeXexp(uint32_t source_version, uint32_t target_version, uint32_t regions, uint8_t fill) {
  std::vector<uint8_t> x(0x1800, fill);
  auto be32 = [&](size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) x[at + i] = uint8_t(v >> (24 - 8 * i));
  };
  std::memcpy(x.data(), "XEX2", 4);
  be32(0x10, 0x400);
  be32(0x14, 1);
  be32(0x18, 0x000005FF);
  be32(0x1C, 0x100);
  be32(0x100, 0x20);
  be32(0x104, target_version);
  be32(0x108, source_version);
  be32(0x400 + 0x178, regions);
  return x;
}

// FM4 copies setup can't use, named: a print it doesn't know (its media ID, regions, version, the prints it
// takes), a Games on Demand package, a console's hard drive install. Made-up headers only.
static void UnknownPrintTests(const Inventory& inv, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "unknown-print";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& f, const std::vector<uint8_t>& d) {
    std::error_code wec;
    fs::create_directories(f.parent_path(), wec);
    std::ofstream(f, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  Check(XexRegionText(0xFF) == "North America" && XexRegionText(0xFFFFFFFFu) == "all regions" &&
            XexRegionText(0xFF0000) == "Australia / New Zealand, Europe" && XexRegionText(0x300) == "Japan, China" &&
            XexVersionText(0x00000408) == "0.0.4.8" && XexVersionText(0x0000000B) == "0.0.0.11",
        "unknown print: regions and versions as players say them");
  // the NTSC-U disc's real regions (0xFF) read from a made-up header at the real offsets
  XexInfo us;
  const std::vector<uint8_t> us_xex = FakeXex(0x26FF1101, 1, 2, kTitleFm4, 0x00000008, 0xFF);
  Check(ParseXexInfo(us_xex.data(), us_xex.size(), us) && us.has_regions && us.regions == 0xFF && us.version == 8,
        "unknown print: the game regions at the security info's +0x178");
  // an extracted Disc 1 of an unknown print (the Chinese / Asia Limited Edition's media ID is not known: a made-up one)
  write(base / "cn" / "default.xex", FakeXex(0x33D8A9EF, 1, 2, kTitleFm4, 0x0000000B, 0x300));
  ScanResult r;
  ScanPaths({base / "cn"}, inv, r, nullptr, {});
  const std::string supported = SupportedPrintsText(inv);
  Check(r.files.size() == 1 && r.files[0].unknown_print && r.files[0].print.media_id == 0x33D8A9EF &&
            r.files[0].note == "a Forza Motorsport 4 disc FM4ever doesn't know (media ID 33D8A9EF, Japan, China, version 0.0.0.11)" &&
            !r.ForSource("fm4.disc1"),
        "unknown print: an extracted folder named with its media ID, regions and version, not used");
  Check(supported == "FM4ever takes these Disc 1s: US, Japanese, European / Australian, US Rev 1, European Rev 1, "
                     "Essentials Edition.",
        "unknown print: the supported prints listed from the inventory (" + supported + ")");
  const std::string log = r.files.empty() ? std::string() : FoundProblemLogLine(inv, r.files[0]);
  Check(log.find("FM4 Disc 1 not used: ") == 0 && log.find("media 33D8A9EF, version 0.0.0.11") != std::string::npos &&
            log.find("regions 00000300") != std::string::npos && log.find(supported) != std::string::npos,
        "unknown print: the log line says which print it was and what is supported (" + log + ")");
  // a Games on Demand package and a hard drive install of FM4 (their header files), and a known print: no log line
  // (MakeStfs writes FM4's title id)
  write(base / "god" / "4D530910" / "00007000" / "0123456789ABCDEF",
        MakeStfs({{"x", false, 0xFFFF, std::vector<uint8_t>(0x1800, 1)}}, kContentTypeGamesOnDemand));
  write(base / "hdd" / "4D530910" / "00004000" / "0123456789ABCDEF",
        MakeStfs({{"x", false, 0xFFFF, std::vector<uint8_t>(0x1800, 2)}}, kContentTypeInstalledGame));
  ScanResult g, h;
  ScanPaths({base / "god"}, inv, g, nullptr, {});
  ScanPaths({base / "hdd"}, inv, h, nullptr, {});
  Check(g.files.size() == 1 && g.files[0].digital == FoundFile::Digital::kGamesOnDemand && g.files[0].kind == FoundKind::kForzaPackage &&
            h.files.size() == 1 && h.files[0].digital == FoundFile::Digital::kDiscInstall && !g.ForSource("fm4.disc1"),
        "digital copy: a Games on Demand package and a hard drive install of FM4 named as such, never Disc 1");
  Check(!g.files.empty() && FoundProblemLogLine(inv, g.files[0]).find("FM4 Games on Demand package not used") == 0 &&
            DigitalCopyText(FoundFile::Digital::kGamesOnDemand).find("FM4ever needs the disc") != std::string::npos,
        "digital copy: logged, and the row's text says what FM4ever needs instead");
  fs::remove_all(base, ec);
}

// The FM4 Title Update where players have it, found by a scan of any folder above it: a 360 drive's
// Content\0000000000000000\4D530910\000B0000\ (the package file, by its name or, renamed, its header), Xenia's content
// folder (the update unpacked: <name>\disc001\ with default.xexp and media.zip, the header in Headers\), older Xenia's
// layout (no profile folder), and below a path longer than MAX_PATH. Another print's own update as Xenia keeps it is
// named by its patch's source version. Made-up files only.
static void UpdateLocationTests(const Inventory& inv, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "update-places";
  fs::remove_all(LongPath(base), ec);
  auto write = [](const fs::path& f, const std::vector<uint8_t>& d) {
    std::error_code wec;
    fs::create_directories(LongPath(f.parent_path()), wec);
    std::ofstream(LongPath(f), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto be32 = [](std::vector<uint8_t>& p, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[at + i] = uint8_t(v >> (24 - 8 * i));
  };
  // the update as a package (LIVE, 0x000B0000, FM4, the US disc's media ID) and as Xenia's unpacked files
  const std::vector<uint8_t> xexp = FakeXexp(0x00000008, 0x00000408, 0xFF, 0x11), media(0x2000, 0x22);
  std::vector<uint8_t> pkg = MakeStfs({{"default.xexp", false, 0xFFFF, xexp}}, kContentTypeTitleUpdate);
  std::memcpy(pkg.data(), "LIVE", 4);
  be32(pkg, 0x354, 0x26FF1101);
  be32(pkg, 0x360, kTitleFm4);
  fs::create_directories(base, ec);
  std::ofstream(base / "inventory.json", std::ios::binary | std::ios::trunc)
      << R"({"schema": 1, "sources": [{"id": "fm4.tu8", "game": "fm4", "kind": "title_update", "display_name": "FM4 Title Update", "size": )"
      << pkg.size() << R"(, "sha1": ")" << ToHex(Sha1::Of(pkg.data(), pkg.size()))
      << R"(", "title_id": "4D530910", "media_id": "26FF1101", "required": true, "file_name": "tu00000008_00000000", "contains": {"default.xexp": ")"
      << ToHex(Sha1::Of(xexp.data(), xexp.size())) << R"(", "media.zip": ")" << ToHex(Sha1::Of(media.data(), media.size()))
      << R"("}, "files": [["default.xexp", )" << xexp.size() << R"(, ")" << ToHex(Sha1::Of(xexp.data(), xexp.size()))
      << R"("], ["media.zip", )" << media.size() << R"(, ")" << ToHex(Sha1::Of(media.data(), media.size())) << R"("]]}]})";
  Inventory small;
  std::string err;
  Check(LoadInventory(base / "inventory.json", small, &err), "update places: the made-up inventory " + err);
  const fs::path usb = base / "usb" / "Content" / "0000000000000000" / "4D530910" / "000B0000";
  write(usb / "tu00000008_00000000", pkg);
  write(base / "renamed" / "Content" / "0000000000000000" / "4D530910" / "000B0000" / "TU_16L6_000000G000000.0000000000048", pkg);
  auto xenia = [&](const fs::path& title_dir) {
    const fs::path tu = title_dir / "000B0000" / "tu00000008_00000000";
    write(tu / "disc001" / "default.xexp", xexp);
    write(tu / "disc001" / "media.zip", media);
    write(tu / "disc002" / "default.xexp", std::vector<uint8_t>(0x1000, 0));  // the second disc's stub
    write(title_dir / "Headers" / "000B0000" / "tu00000008_00000000.header", std::vector<uint8_t>(0x1000, 0x33));
    return tu / "disc001";
  };
  const fs::path canary = xenia(base / "xenia_canary" / "content" / "0000000000000000" / "4D530910");
  const fs::path older = xenia(base / "Documents" / "Xenia" / "content" / "4D530910");
  fs::path deep = base / "deep";
  while (PathToUtf8(deep).size() < 300) deep /= "a folder with a long name for the deep-path case";
  write(deep / "Content" / "0000000000000000" / "4D530910" / "000B0000" / "tu00000008_00000000", pkg);
  auto found = [&](const fs::path& root) {
    ScanResult r;
    ScanPaths({root}, small, r, nullptr, {});
    const FoundFile* f = r.ForSource("fm4.tu8");
    return f ? DisplayPath(f->path) : std::string();  // (a scan walks the \\?\ form of a folder)
  };
  const std::string usb_tu = DisplayPath(LongPath(usb / "tu00000008_00000000"));
  Check(found(base / "usb") == usb_tu && found(usb) == usb_tu,
        "update places: a 360 drive's Content folder, picked at the drive or at 000B0000");
  Check(!found(base / "renamed").empty(), "update places: a renamed copy found by its header");
  Check(found(base / "xenia_canary") == DisplayPath(LongPath(canary)) && found(base / "Documents") == DisplayPath(LongPath(older)),
        "update places: Xenia's unpacked update (Canary's profile folder, and older Xenia's) found from the top folder");
  Check(!found(base / "deep").empty(), "update places: found below a path longer than MAX_PATH");
  // Xenia's copy of another print's own update (the Japanese disc's tu0000000b, the European disc's older tu00000009 v2
  // and a changed copy of its final v3: the real inventory's editions), an older US update and a changed
  // copy of 0.0.4.8, all unpacked
  auto folder = [&](const char* name, const std::vector<uint8_t>& patch) {
    const fs::path d = base / "others" / name / "disc001";
    write(d / "default.xexp", patch);
    write(d / "media.zip", media);
    ScanResult r;
    ScanPaths({d}, inv, r, nullptr, {});
    return r;
  };
  const ScanResult jp = folder("tu0000000b_00000000", FakeXexp(0x0000000B, 0x0000030B, 0xFD00, 0x44)),
                   eu_v2 = folder("tu00000009_00000000 v2", FakeXexp(0x00000009, 0x00000209, 0xFF0000, 0x47)),
                   eu_changed = folder("tu00000009_00000000 v3 changed", FakeXexp(0x00000009, 0x00000309, 0xFF0000, 0x48)),
                   old = folder("us-v1", FakeXexp(0x00000008, 0x00000108, 0xFF, 0x55)),
                   changed = folder("us-changed", FakeXexp(0x00000008, 0x00000408, 0xFF, 0x66));
  Check(jp.files.size() == 1 && jp.files[0].update_row == "fm4.tu8" && !jp.files[0].update_older &&
            jp.files[0].info.media_id == 0x633772A0 && jp.files[0].problem.empty() && !jp.ForSource("fm4.tu8") &&
            old.files.size() == 1 && old.files[0].update_row == "fm4.tu8" && old.files[0].update_older &&
            changed.files.size() == 1 && changed.files[0].problem == "default.xexp differs from the original update",
        "update places: Xenia's Japanese update named as that disc's own, an older US one as older, a changed 0.0.4.8 refused");
  Check(eu_v2.files.size() == 1 && eu_v2.files[0].update_row == "fm4.tu8" && eu_v2.files[0].update_older &&
            eu_v2.files[0].info.media_id == 0x61D62D9F && !eu_v2.ForSource("fm4.tu8") && eu_changed.files.size() == 1 &&
            eu_changed.files[0].problem == "default.xexp differs from the original update" &&
            eu_changed.files[0].problem_details.find("b2550731e4a1185ab585a2cd71f2fbf60a56825a") != std::string::npos,
        "update places: Xenia's older European update (0.0.0.9 to 0.0.2.9) named as older, a changed copy of its final one "
        "(to 0.0.3.9) refused against that one's SHA-1");
  Layout none;
  none.paths.user = base / "no-user";
  const ContentState j4_state = ComputeState(inv, none, jp);
  const SourceState* j4 = j4_state.Find("fm4.tu8");
  Check(j4 && j4->other_edition_update == 0x633772A0 && j4->light == Light::kNotFound && !j4->older_edition_update,
        "update places: the row says the Japanese disc's own update was found");
  Check(!jp.files.empty() && FoundProblemLogLine(inv, jp.files[0]).find("Japanese disc's own update") != std::string::npos,
        "update places: logged as the Japanese disc's own update");
  const ContentState e4_state = ComputeState(inv, none, eu_v2);
  const SourceState* e4 = e4_state.Find("fm4.tu8");
  Check(e4 && e4->older_update && e4->older_edition_update && e4->older_edition_update->id == "fm4.tu8.eu" &&
            e4->light == Light::kNotFound &&
            FoundProblemLogLine(inv, eu_v2.files[0]).find("an older update for the European / Australian disc") != std::string::npos,
        "update places: the row and the log say an older European update was found");
  fs::remove_all(LongPath(base), ec);
}

// The European / Australian disc's final title update (tu00000009 v3, media 61D62D9F) is the same game as
// 0.0.4.8 and installs as the Title Update: found as a package (by its name or header, loose or in a zip) or as Xenia's
// unpacked folder, checked against its own SHA-1 / file list, installed, and named on the row; its older updates (other
// sizes, other patch versions) refused as older. Made-up packages and folders on a made-up inventory, the real
// inventory's facts, and the owner's real package when it is (skipped otherwise).
static void EuropeanUpdateTests(const Inventory& real, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "eu-update";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& f, const std::vector<uint8_t>& d) {
    std::error_code wec;
    fs::create_directories(f.parent_path(), wec);
    std::ofstream(f, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto be32 = [](std::vector<uint8_t>& p, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[at + i] = uint8_t(v >> (24 - 8 * i));
  };
  auto hex = [](const std::vector<uint8_t>& d) { return ToHex(Sha1::Of(d.data(), d.size())); };
  // The real inventory: the European update as an edition of fm4.tu8, its files the US update's with the three .xexp
  // changed, and the texts the row and the found window use
  const InventorySource* eu = real.UpdateEdition("fm4.tu8", 0x61D62D9F);
  const InventorySource* us = real.Find("fm4.tu8");
  Check(eu && us && eu->id == "fm4.tu8.eu" && eu->sha1 == "1078cd0e67477ed7ae709fda21ce9f6c78ecd476" &&
            eu->size == 8245248 && eu->file_name == "tu00000009_00000000" && eu->version == "0.0.3.9" &&
            eu->files.size() == us->files.size() && !real.UpdateEdition("fm4.tu8", 0x633772A0) &&
            !real.UpdateEdition("fm4.tu8", 0x26FF1101) && !real.Disc1Edition(0x61D62D9F)->edition_of.empty(),
        "European update: an edition of the Title Update in the inventory, the same size as ours");
  if (!eu || !us) return;
  int same = 0, xexp_differ = 0;
  for (const PackFile& f : eu->files) {
    for (const PackFile& g : us->files) {
      if (f.path != g.path) continue;
      if (f.sha1 == g.sha1 && f.size == g.size) ++same;
      else if (f.path.ends_with(".xexp")) ++xexp_differ;
    }
  }
  Check(same == 2 && xexp_differ == 3, "European update: media.zip and LeMans\\patch_bin.zip ours, the three .xexp its own");
  Check(UpdateFileText(*eu) == "tu00000009_00000000 (about 8.2 MB)" &&
            FinalUpdatesText(real) == ", or the European / Australian disc's final update" &&
            OlderEditionUpdateText(*eu) ==
                "an older European update: FM4ever needs its final update (v3) or the US Title Update 0.0.4.8",
        "European update: the texts (" + OlderEditionUpdateText(*eu) + ")");

  // A made-up inventory: the US update (package and files) and the European one as its edition; Disc 1 and the
  // European Disc 1 for the patches' source versions
  const std::vector<uint8_t> us_xexp = FakeXexp(0x00000008, 0x00000408, 0xFF, 0x11), eu_xexp = FakeXexp(0x00000009, 0x00000309, 0xFF0000, 0x12),
                             us_speech(0x1800, 0x21), eu_speech(0x1800, 0x22), media(0x2000, 0x33);
  auto package = [&](const std::vector<uint8_t>& xexp, const std::vector<uint8_t>& speech, uint32_t media_id, size_t pad) {
    std::vector<uint8_t> extra(0x1000 * (1 + pad), 0x44);
    std::vector<uint8_t> p = MakeStfs({{"disc001", true, 0xFFFF, {}},
                                       {"default.xexp", false, 0, xexp},
                                       {"media.zip", false, 0, media},
                                       {"SpeechFacade_default.xexp", false, 0, speech},
                                       {"disc002", true, 0xFFFF, {}},
                                       {"default.xexp", false, 4, extra}},
                                      kContentTypeTitleUpdate);
    std::memcpy(p.data(), "LIVE", 4);
    be32(p, 0x354, media_id);
    return p;
  };
  const std::vector<uint8_t> us_pkg = package(us_xexp, us_speech, 0x26FF1101, 0), eu_pkg = package(eu_xexp, eu_speech, 0x61D62D9F, 0),
                             eu_old = package(FakeXexp(0x00000009, 0x00000209, 0xFF0000, 0x13), eu_speech, 0x61D62D9F, 3);
  Check(us_pkg.size() == eu_pkg.size() && eu_old.size() != eu_pkg.size(), "European update: the made-up packages' sizes");
  fs::create_directories(base, ec);
  std::ofstream(base / "inventory.json", std::ios::binary | std::ios::trunc)
      << R"({"schema": 1, "sources": [)"
      << R"({"id": "fm4.disc1", "game": "fm4", "kind": "disc", "display_name": "Disc 1", "title_id": "4D530910", "media_id": "26FF1101", "short_name": "US", "version": "0.0.0.8"},)"
      << R"({"id": "fm4.tu8", "game": "fm4", "kind": "title_update", "display_name": "FM4 Title Update", "size": )" << us_pkg.size()
      << R"(, "sha1": ")" << hex(us_pkg) << R"(", "title_id": "4D530910", "media_id": "26FF1101", "required": true, "file_name": "tu00000008_00000000", )"
      << R"("contains": {"default.xexp": ")" << hex(us_xexp) << R"(", "media.zip": ")" << hex(media) << R"("}, "files": [)"
      << R"(["SpeechFacade_default.xexp", )" << us_speech.size() << R"(, ")" << hex(us_speech) << R"("], ["default.xexp", )" << us_xexp.size()
      << R"(, ")" << hex(us_xexp) << R"("], ["media.zip", )" << media.size() << R"(, ")" << hex(media) << R"("]]}], "editions": [)"
      << R"({"id": "fm4.disc1.eu", "edition_of": "fm4.disc1", "game": "fm4", "kind": "disc", "display_name": "Disc 1, Europe", "media_id": "61D62D9F", "short_name": "European / Australian", "version": "0.0.0.9"},)"
      << R"({"id": "fm4.tu8.eu", "edition_of": "fm4.tu8", "game": "fm4", "kind": "title_update", "display_name": "FM4 Title Update, Europe", "short_name": "European / Australian", "size": )"
      << eu_pkg.size() << R"(, "sha1": ")" << hex(eu_pkg) << R"(", "title_id": "4D530910", "media_id": "61D62D9F", "version": "0.0.3.9", "file_name": "tu00000009_00000000", )"
      << R"("contains": {"default.xexp": ")" << hex(eu_xexp) << R"(", "media.zip": ")" << hex(media) << R"("}, "files_from": "fm4.tu8", "files_changed": [)"
      << R"(["SpeechFacade_default.xexp", )" << eu_speech.size() << R"(, ")" << hex(eu_speech) << R"("], ["default.xexp", )" << eu_xexp.size()
      << R"(, ")" << hex(eu_xexp) << R"("]]}]})";
  Inventory inv;
  std::string err;
  Check(LoadInventory(base / "inventory.json", inv, &err) && inv.UpdateEdition("fm4.tu8", 0x61D62D9F) &&
            inv.UpdateEdition("fm4.tu8", 0x61D62D9F)->files.size() == 3,
        "European update: the made-up inventory " + err);
  const InventorySource* ed = inv.UpdateEdition("fm4.tu8", 0x61D62D9F);
  if (!ed) return;

  // 1. Found: by its name, renamed (by its header), in a zip, as Xenia's unpacked folder; ours still as ours
  write(base / "usb" / "tu00000009_00000000", eu_pkg);
  write(base / "renamed" / "TU_EU_final", eu_pkg);
  write(base / "us" / "tu00000008_00000000", us_pkg);
  write(base / "old" / "tu00000009_00000000", eu_old);
  fs::create_directories(base / "zipped", ec);
  Check(WriteZip(base / "zipped" / "eu update.zip", {{"tu00000009_00000000", eu_pkg, 8}}, false), "European update: the made-up zip");
  const fs::path xenia = base / "xenia" / "content" / "0000000000000000" / "4D530910" / "000B0000" / "tu00000009_00000000";
  write(xenia / "disc001" / "default.xexp", eu_xexp);
  write(xenia / "disc001" / "media.zip", media);
  write(xenia / "disc001" / "SpeechFacade_default.xexp", eu_speech);
  write(xenia / "disc002" / "default.xexp", std::vector<uint8_t>(0x1000, 0));
  auto scan = [&](const fs::path& root) {
    ScanResult r;
    ScanPaths({root}, inv, r, nullptr, {});
    return r;
  };
  const ScanResult by_name = scan(base / "usb"), renamed = scan(base / "renamed"), zipped = scan(base / "zipped"),
                   unpacked = scan(base / "xenia"), ours = scan(base / "us"), older = scan(base / "old");
  auto as_eu = [](const ScanResult& r) {
    const FoundFile* f = r.ForSource("fm4.tu8");
    return f && f->edition == "fm4.tu8.eu" && f->kind == FoundKind::kTitleUpdate && f->problem.empty();
  };
  Check(as_eu(by_name) && as_eu(renamed) && as_eu(zipped) && as_eu(unpacked),
        "European update: found as the Title Update by its name, by its header, in a zip, and as Xenia's folder");
  Check(ours.ForSource("fm4.tu8") && ours.ForSource("fm4.tu8")->edition.empty(), "European update: ours still found as ours");
  Check(older.files.size() == 1 && !older.ForSource("fm4.tu8") && older.files[0].update_row == "fm4.tu8" &&
            older.files[0].update_older && older.files[0].info.media_id == 0x61D62D9F,
        "European update: an older one (another size) not used, named as older");
  Check(FoundProblemLogLine(inv, *by_name.ForSource("fm4.tu8")).find("(the European / Australian disc's final update)") != std::string::npos,
        "European update: logged as found, named");
  // Xenia's folder with a file of ours in it (mixed): refused against the European list
  const fs::path mixed = base / "mixed" / "disc001";
  write(mixed / "default.xexp", eu_xexp);
  write(mixed / "media.zip", media);
  write(mixed / "SpeechFacade_default.xexp", std::vector<uint8_t>(0x1900, 0x21));
  const ScanResult mixed_r = scan(mixed);
  Check(mixed_r.files.size() == 1 && !mixed_r.ForSource("fm4.tu8") && !mixed_r.files[0].problem.empty(),
        "European update: a folder that mixes its files with others refused (" +
            (mixed_r.files.empty() ? std::string() : mixed_r.files[0].problem) + ")");

  // 2. The row and the plan: found as that edition; installed from the package, the zip and the folder, checked
  // against its own SHA-1 and list, and named as installed
  Layout l;
  l.paths.game = base / "install" / "game";
  l.paths.update = base / "install" / "update";
  l.paths.user = base / "install" / "user";
  fs::create_directories(l.paths.game, ec);
  for (const ScanResult* r : {&by_name, &zipped, &unpacked}) {
    fs::remove_all(l.paths.update, ec);
    const ContentState st = ComputeState(inv, l, *r);
    const SourceState* row = st.Find("fm4.tu8");
    Check(row && row->light == Light::kFound && row->found_edition == ed && !row->edition, "European update: the row found it as that edition");
    std::vector<InstallItem> items = PlanInstall(st);
    Check(items.size() == 1 && items[0].kind == InstallItem::Kind::kTitleUpdate && items[0].source_id == "fm4.tu8" &&
              items[0].src == ed && items[0].sha1 == ed->sha1,
          "European update: planned as the Title Update, checked as itself");
    if (items.size() != 1) continue;
    std::string e;
    const bool ok = PrepareInstall(items, &e) && InstallTitleUpdate(items[0], l, [](uint64_t, const char*) {}, &e);
    Check(ok && ReadAll(l.paths.update / "default.xexp") == eu_xexp && ReadAll(l.paths.update / "SpeechFacade_default.xexp") == eu_speech &&
              ReadAll(l.paths.update / "media.zip") == media && ReadAll(l.paths.game / "default.xexp") == eu_xexp &&
              !fs::exists(l.paths.update / "disc002", ec),
          "European update: installed as the update, its .xexp beside the game (" + e + ")");
    const ContentState in_state = ComputeState(inv, l, ScanResult{});
    const SourceState* in = in_state.Find("fm4.tu8");
    Check(in && in->light == Light::kInstalled && in->edition == ed, "European update: the row says which update is installed");
  }
  // ours installed afterwards: named as ours again
  {
    fs::remove_all(l.paths.update, ec);
    std::vector<InstallItem> items = PlanInstall(ComputeState(inv, l, ours));
    std::string e;
    Check(items.size() == 1 && PrepareInstall(items, &e) && InstallTitleUpdate(items[0], l, [](uint64_t, const char*) {}, &e) &&
              ReadAll(l.paths.update / "default.xexp") == us_xexp,
          "European update: ours installs as before (" + e + ")");
    const ContentState in_state = ComputeState(inv, l, ScanResult{});
    const SourceState* in = in_state.Find("fm4.tu8");
    Check(in && in->light == Light::kInstalled && !in->edition, "European update: ours installed, named as ours");
  }
  // a package of the European update's size and header that isn't it: refused by its SHA-1, named
  Layout empty = l;
  empty.paths.update = base / "none";
  {
    std::vector<uint8_t> bad = eu_pkg;
    bad[bad.size() - 1] ^= 0xFF;
    write(base / "bad" / "tu00000009_00000000", bad);
    std::vector<InstallItem> items = PlanInstall(ComputeState(inv, empty, scan(base / "bad")));
    std::string e;
    const bool refused = items.size() == 1 && PrepareInstall(items, &e) && !InstallTitleUpdate(items[0], l, [](uint64_t, const char*) {}, &e);
    Check(refused && e.find("this isn't the European / Australian disc's final update: its SHA-1 doesn't match") == 0 &&
              ReadAll(l.paths.update / "default.xexp") == us_xexp,
          "European update: a damaged copy refused, the installed update untouched (" + e + ")");
  }
  // an older European update found: the row names it with what FM4ever takes
  {
    const ContentState row_state = ComputeState(inv, empty, older);
    const SourceState* row = row_state.Find("fm4.tu8");
    Check(row && row->light == Light::kNotFound && row->older_update && row->older_edition_update == ed,
          "European update: an older one on the row");
  }

  // 3. Real files (Turn 10 data, never in the repo), when present: v3 found and installed as the update with
  // its own files; v2 and v1 named as older
  const fs::path real_dir = "eu-tu";
  if (!fs::exists(real_dir / "tu9_0", ec)) {
    std::printf("skip  European update: not here\n");
  } else {
    const fs::path v3 = base / "real" / "v3", v2 = base / "real" / "v2", v1 = base / "real" / "v1";
    ScanResult r3, r2, r1;
    ScanPaths({real_dir / "tu9_0"}, real, r3, nullptr, {});
    ScanPaths({real_dir / "tu9_1"}, real, r2, nullptr, {});
    ScanPaths({real_dir / "tu9_2"}, real, r1, nullptr, {});
    const FoundFile* f3 = r3.ForSource("fm4.tu8");
    Check(f3 && f3->edition == "fm4.tu8.eu", "European update (real): v3 found as the Title Update, the European edition");
    Check(r2.files.size() == 1 && r2.files[0].update_older && !r2.ForSource("fm4.tu8") && r1.files.size() == 1 &&
              r1.files[0].update_older && !r1.ForSource("fm4.tu8"),
          "European update (real): v2 and v1 named as older updates, not used");
    Layout rl;
    rl.paths.game = base / "real" / "game";
    rl.paths.update = base / "real" / "update";
    rl.paths.user = base / "real" / "user";
    fs::create_directories(rl.paths.game, ec);
    std::vector<InstallItem> items = PlanInstall(ComputeState(real, rl, r3));
    std::string e;
    const bool ok = items.size() == 1 && PrepareInstall(items, &e) && InstallTitleUpdate(items[0], rl, [](uint64_t, const char*) {}, &e);
    bool files_ok = ok;
    for (const PackFile& f : eu->files) {
      const std::vector<uint8_t> d = ReadAll(rl.paths.update / PathFromUtf8(f.path));
      files_ok = files_ok && d.size() == f.size && hex(d) == f.sha1;
    }
    Check(files_ok, "European update (real): installed, each file as the inventory lists it (" + e + ")");
    const ContentState in_state = ComputeState(real, rl, ScanResult{});
    const SourceState* in = in_state.Find("fm4.tu8");
    Check(in && in->light == Light::kInstalled && in->edition == eu, "European update (real): the installed one named by its patch version");
  }
  fs::remove_all(base, ec);
}

// A new version unzipped into a new folder of a normal install (the data folder shared) names the earlier
// install that has the game files; the same folder, a portable install, or an earlier one without them: nothing.
// After a conversion failed, the FM4 files it read against the original ones. A made-up inventory (two prints of
// Disc 1, two updates, two packs, one with another release) and made-up installs: missing, changed, not an original, not
// installed; a file of another edition never called changed; a print without a list said to be unchecked.
static void Fm4FilesTests(const Inventory& real, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "fm4-files";
  fs::remove_all(base, ec);
  auto write = [](const fs::path& f, const std::vector<uint8_t>& d) {
    std::error_code wec;
    fs::create_directories(f.parent_path(), wec);
    std::ofstream(f, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };
  auto text = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
  auto listed = [](const std::string& path, const std::vector<uint8_t>& d) {
    return PackFile{path, d.size(), ToHex(Sha1::Of(d.data(), d.size()))};
  };
  // The real inventory: every print, update and pack has its list, so only a print setup doesn't know goes unchecked.
  size_t without = 0;
  bool supra = false;
  for (const auto* list : {&real.sources, &real.editions}) {
    for (const InventorySource& s : *list) {
      if (s.game != "fm4" && s.edition_of.empty()) continue;
      if (s.id != "fm4.disc2") without += s.files.empty();
    }
  }
  for (const PackFile& f : real.Find("fm4.disc1")->files) supra = supra || (f.path == "Media/cars/TOY_6_Supra_05.zip" && f.size == 8646847);
  Check(without == 0 && supra, "FM4 files: a list for every print, update and pack in the inventory");

  const std::vector<uint8_t> car = text("the car"), us_strings = text("US strings"), eu_strings = text("EU strings"),
                             us_xexp = FakeXexp(0x00000008, 0x00000408, 0xFF, 0x11), eu_xexp = FakeXexp(0x00000009, 0x00000309, 0xFF0000, 0x12),
                             update = text("the update"), pack = text("the pack"), names = text("names"), names2 = text("names, again");
  Inventory inv;
  auto row = [](const char* id, const char* kind, const char* name, const char* file) {
    InventorySource s;
    s.id = id, s.game = "fm4", s.kind = kind, s.display_name = name, s.file_name = file, s.title_id = kTitleFm4;
    return s;
  };
  InventorySource disc = row("fm4.disc1", "disc", "Disc 1", "");
  disc.media_id = 0x26FF1101;
  disc.files = {listed("Media/cars/A.zip", car), listed("Media/Strings.str", us_strings), listed("Media/US.bin", car)};
  InventorySource tu = row("fm4.tu8", "title_update", "Title Update", "tu00000008_00000000");
  tu.files = {listed("default.xexp", us_xexp), listed("media.zip", update)};
  InventorySource one = row("fm4.pack.1", "disc2_pack", "First Car Pack", "4d53091000000001");
  one.files = {listed("Media/DLCZips/1_pri_65.zip", pack)};
  InventorySource two = row("fm4.pack.27", "dlc", "January Pack", "02FDAA4D");
  two.files = {listed("Media/DLCZips/27_pri_65.zip", pack), listed("Media/Names.str", names)};
  PackRelease again;
  again.files = {listed("Media/DLCZips/27_pri_65.zip", pack), listed("Media/Names.str", names2)};
  two.other_releases = {again};
  inv.sources = {disc, tu, one, two};
  InventorySource eu = row("fm4.disc1.eu", "disc", "Disc 1, Europe", "");
  eu.edition_of = "fm4.disc1", eu.media_id = 0x61D62D9F;
  eu.files = {listed("Media/cars/A.zip", car), listed("Media/Strings.str", eu_strings)};
  InventorySource eu_tu = row("fm4.tu8.eu", "title_update", "Title Update, Europe", "tu00000009_00000000");
  eu_tu.edition_of = "fm4.tu8", eu_tu.version = "0.0.3.9";
  eu_tu.files = {listed("default.xexp", eu_xexp), listed("media.zip", update)};
  inv.editions = {eu, eu_tu};

  Layout l;
  auto fresh = [&](uint32_t media) {
    fs::remove_all(base / "in", ec);
    l = {};
    l.exe_dir = base / "in";
    l.paths.game = l.exe_dir / "game";
    l.paths.update = l.exe_dir / "update";
    l.paths.user = l.paths.content = l.exe_dir / "user";
    write(l.paths.game / "default.xex", FakeXex(media, 1, 2));
    write(l.paths.game / "Media" / "cars" / "A.zip", car);
    write(l.paths.game / "Media" / "Strings.str", us_strings);
    write(l.paths.game / "Media" / "US.bin", car);
    write(l.paths.game / "default.xexp", us_xexp);
    write(l.paths.update / "default.xexp", us_xexp);
    write(l.paths.update / "media.zip", update);
    write(ContentStore(l) / "00000002" / "02FDAA4D" / "Media" / "DLCZips" / "27_pri_65.zip", pack);
    write(ContentStore(l) / "00000002" / "02FDAA4D" / "Media" / "Names.str", names);
  };
  auto said = [](const Fm4FileReport& r) {
    std::string s;
    for (const Fm4FileProblem& p : r.problems) {
      s += p.src->id + ":" + (p.fault == Fm4FileFault::kMissing ? "missing:" : p.fault == Fm4FileFault::kChanged ? "changed:"
                              : p.fault == Fm4FileFault::kNotOriginal ? "extra:" : "unreadable:") + p.path + " ";
    }
    for (const InventorySource* p : r.no_list) s += p->id + ":unchecked ";
    return s;
  };
  auto check = [&](const Fm4Reads& reads) { return Fm4FileChecker(inv, l).Check(reads, 4); };
  const Fm4Reads all = {"game\tmedia/cars/a.zip", "game\tMedia/Strings.str", "game\tmedia/us.bin", "game\tdefault.xexp",
                        "game\tmedia/cars", "game\tmedia/cars/NOT_ON_DISC_99.zip", "update\tmedia.zip", "update\tdefault.xexp",
                        "store\t02fdaa4d/media/dlczips/27_pri_65.zip", "store\t02FDAA4D/Media/Names.str",
                        "store\t02FDAA4D/Media/DLCZips/28_pri_65.zip", "store\t4d53091000000001/Media/DLCZips/1_pri_65.zip",
                        "store\t4d53091048000999/Media/x.zip", "elsewhere\tx"};
  fresh(0x26FF1101);
  Check(said(check(all)).empty(), "FM4 files: an original install: nothing wrong, whatever was only looked for (" + said(check(all)) + ")");
  fs::remove(l.paths.game / "Media" / "cars" / "A.zip", ec);
  write(l.paths.update / "media.zip", text("the updatE"));
  write(ContentStore(l) / "00000002" / "02FDAA4D" / "Media" / "DLCZips" / "28_pri_65.zip", car);
  Fm4FileReport r = check(all);
  Check(said(r) == "fm4.disc1:missing:Media/cars/A.zip fm4.tu8:changed:media.zip fm4.pack.27:extra:Media/DLCZips/28_pri_65.zip ",
        "FM4 files: missing, changed (the same size) and not an original, in inventory order (" + said(r) + ")");
#ifdef _WIN32
  const char *zip = "Media\\cars\\A.zip", *extra = "Media\\DLCZips\\28_pri_65.zip";
#else
  const char *zip = "Media/cars/A.zip", *extra = "Media/DLCZips/28_pri_65.zip";
#endif
  Check(Fm4FilesText(r) == std::string("In your installed Disc 1, ") + zip + " is missing. In your installed Title Update, media.zip was "
                           "changed or is damaged. In your installed January Pack, " + extra + " isn't one of its original files.",
        "FM4 files: the message: " + Fm4FilesText(r));
  const std::string restore = RestoreFm4Text(r.Rows(), l, "the cars");
  Check(restore == "You'll need your Forza Motorsport 4 disc files, the Title Update's file and the January Pack's file again. "
                   "To restore the original files, close Setup and delete the folders " + DisplayPath(l.paths.game) + ", " +
                       DisplayPath(l.paths.update) + " and " + DisplayPath(ContentStore(l) / "00000002" / "02FDAA4D") +
                       ". Open Setup again and install Disc 1, the Title Update and the January Pack, then the cars.",
        "FM4 files: how to put them back: " + restore);
  Check(RestoreFm4Text({inv.Find("fm4.pack.1")}, l).starts_with("You'll need your Forza Motorsport 4 disc files again. To restore "),
        "FM4 files: a pack of Disc 2 needs the disc files");
  Check(RestoreFm4Text({inv.Find("fm4.pack.1")}, l).ends_with("Open Setup again and install Disc 2."),
        "FM4 files: a pack of Disc 2 comes back with Disc 2");
  // what the message says works: the folder gone, setup counts it as not installed, so it installs again
  Check(ComputeState(inv, l, {}).Find("fm4.disc1")->light == Light::kInstalled, "FM4 files: Disc 1 counts as installed with a file missing");
  fs::remove_all(l.paths.game, ec);
  Check(ComputeState(inv, l, {}).Find("fm4.disc1")->light == Light::kNotFound, "FM4 files: its folder deleted, Disc 1 can be installed again");

  // Another edition's genuine files are never called changed, and never missing from a print that hasn't them.
  fresh(0x61D62D9F);
  fs::remove(l.paths.game / "Media" / "US.bin", ec);
  Check(said(check(all)).empty(), "FM4 files: the European print with the US print's strings and update: all original (" + said(check(all)) + ")");
  write(l.paths.game / "Media" / "Strings.str", eu_strings);
  write(l.paths.update / "default.xexp", eu_xexp);
  write(ContentStore(l) / "00000002" / "02FDAA4D" / "Media" / "Names.str", names2);
  Check(said(check(all)).empty(), "FM4 files: its own strings, update and a pack's other release: all original (" + said(check(all)) + ")");
  write(l.paths.game / "Media" / "Strings.str", text("no strings"));
  Check(said(check(all)) == "fm4.disc1:changed:Media/Strings.str ", "FM4 files: a file no print has: changed (" + said(check(all)) + ")");
  // A print or an update setup has no list of: an unknown file is unchecked, never changed; a known one is fine.
  fresh(0x12345678);
  Check(said(check(all)).empty(), "FM4 files: an unknown print whose files are known ones: nothing to say (" + said(check(all)) + ")");
  write(l.paths.game / "Media" / "Strings.str", text("other strings"));
  fs::remove(l.paths.game / "Media" / "cars" / "A.zip", ec);
  write(l.paths.update / "default.xexp", FakeXexp(0x00000008, 0x00000108, 0xFF, 0x55));
  r = check(all);
  Check(said(r) == "fm4.disc1:unchecked fm4.tu8:unchecked " && Fm4FilesText(r).empty(),
        "FM4 files: an unknown print and update: said to be unchecked (" + said(r) + ")");

  // The lists fm4reads.py writes, and the packs left out of the career races.
  fresh(0x26FF1101);
  write(base / "reads" / "CAR_1" / "100.txt", text("game\tMedia/cars/A.zip\nstore\t02FDAA4D/Media/Names.str\n"));
  write(base / "reads" / "CAR_1" / "101.txt", text("game\tMedia/cars/A.zip\r\nnot a line\n"));
  write(base / "reads" / "CAR_2" / "102.txt", text("update\tmedia.zip\n"));
  Check(LoadFm4Reads(base / "reads", {"CAR_1", "CAR_3"}) == Fm4Reads{"game\tMedia/cars/A.zip", "store\t02FDAA4D/Media/Names.str"},
        "FM4 files: a car's lists read, its processes' together");
  InventoryPort port;
  port.name = "2010 Test Car", port.package = "4d53091048000999";
  inv.ports = {port};
  Fm4FileReport found;
  std::string notice = CareerPacksNotice(inv, l, {"02FDAA4D", "4d53091048000999"}, 2, &found);
  Check(found.problems.empty() && notice == "Setup left the January Pack and the 2010 Test Car out of the career races, because a file couldn't be used.",
        "FM4 files: packs left out of the career races, nothing wrong seen: " + notice);
  write(ContentStore(l) / "00000002" / "02FDAA4D" / "Media" / "DLCZips" / "27_pri_65" / "media" / "db" / "patch" / "1_merge.slt", car);
  notice = CareerPacksNotice(inv, l, {"02FDAA4D"}, 2, &found);
  Check(found.Rows().size() == 1 && notice.starts_with("The cars of the January Pack were left out of the career races. In your installed January Pack, Media") &&
            notice.ends_with("1_merge.slt isn't one of its original files.") && CareerPacksNotice(inv, l, {}, 2, &found).empty(),
        "FM4 files: a pack left out with a file that isn't its own: " + notice);
  fs::remove_all(base, ec);
}

static void ProgramFolderRecordTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "program-record";
  fs::remove_all(base, ec);
  auto layout_of = [&](const fs::path& exe, bool portable) {
    Layout l;
    l.exe_dir = exe;
    l.paths.portable = portable;
    l.paths.game = exe / "game";
    l.paths.update = exe / "update";
    l.paths.user = base / "data" / "user";
    return l;
  };
  const fs::path a = base / "FM4ever", b = base / "FM4ever-0.7.7" / "FM4ever";
  fs::create_directories(a / "game", ec);
  fs::create_directories(b, ec);
  std::ofstream(a / "game" / "default.xex", std::ios::binary) << "x";
  std::ofstream(a / kSetupExeName, std::ios::binary) << "x";
  std::ofstream(b / kSetupExeName, std::ios::binary) << "x";
  const Layout la = layout_of(a, false), lb = layout_of(b, false);
  Check(EarlierInstallWithGame(lb).empty() && RecordProgramFolder(lb) && !fs::exists(lb.paths.user / kProgramFolderRecord, ec),
        "program record: nothing recorded yet; a folder without Disc 1 records nothing");
  Check(RecordProgramFolder(la) && EarlierInstallWithGame(lb) == a && EarlierInstallWithGame(la).empty(),
        "program record: the folder with Disc 1 recorded; a new folder names it; that folder itself names nothing");
  Check(EarlierInstallWithGame(layout_of(b, true)).empty(), "program record: a portable install names nothing");
  Layout configured = lb;
  configured.from_config = true;  // the dev tree: its paths from fm4.toml
  Check(EarlierInstallWithGame(configured).empty(), "program record: a layout moved by path settings names nothing");
  fs::remove(a / "game" / "default.xex", ec);
  Check(EarlierInstallWithGame(lb).empty(), "program record: an earlier folder without its game files is not named");
  fs::remove_all(base, ec);
}

// (GitHub issue 26): another game's title update (FM3's, Forza Horizon's). Recognised by its header whatever it is
// called (a loose file, a zip entry under Xbox LIVE's name or another); its row Installed once what reads it has it, never
// claiming an update the cars weren't converted with; the "what setup found" window counts it under its own game.
// Made-up packages only (no game data).
static void TitleUpdateRowTests(const Inventory& inv, const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "title-update-rows";
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  auto be32 = [](std::vector<uint8_t>& p, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[at + i] = uint8_t(v >> (24 - 8 * i));
  };
  // an update package: LIVE, type 0x000B0000, the title and media ids given; `extra` blocks more for another version
  auto update = [&](uint32_t title, uint32_t media, size_t extra) {
    const std::vector<uint8_t> xexp(0x1800 + extra * 0x1000, 0x5A);
    std::vector<uint8_t> p = MakeStfs({{"default.xexp", false, 0xFFFF, xexp}}, kContentTypeTitleUpdate);
    std::memcpy(p.data(), "LIVE", 4);
    be32(p, 0x354, media);
    be32(p, 0x360, title);
    return p;
  };
  auto write = [](const fs::path& f, const std::vector<uint8_t>& d) {
    std::error_code wec;
    fs::create_directories(f.parent_path(), wec);
    std::ofstream(f, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
  };

  // 1. Recognition on the inventory's own rows (headers only): title, type 0x000B0000 and media id at the row's size,
  // whatever the name; another version (another size), another disc's media id, another type or title: not the row.
  const InventorySource* fm3 = inv.Find("fm3.tu4");
  const InventorySource* fh1 = inv.Find("fh1.tu1");
  const InventorySource* fm4 = inv.Find("fm4.tu8");
  Check(fm3 && fh1 && fm4 && fm3->media_id == 0x0CC8C158 && fh1->media_id == 0x4000D145 && fm4->media_id == 0x26FF1101 &&
            fm3->size == 3137536 && fh1->size == 15728640,
        "title updates: the rows' media ids (each its disc's) and sizes");
  if (!fm3 || !fh1 || !fm4) return;
  auto match = [&](uint32_t title, uint32_t type, uint32_t media, uint64_t size, const char* name) {
    PackageInfo info;
    info.title_id = title;
    info.content_type = type;
    info.media_id = media;
    const InventorySource* s = MatchPackage(inv, info, base / name, size);
    return s ? s->id : std::string("-");
  };
  Check(match(kTitleFm3, kContentTypeTitleUpdate, 0x0CC8C158, fm3->size, "fm3 update.bin") == "fm3.tu4" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0x4000D145, fh1->size, "TU_FH1_15RS22D_000000G000000.0000000000412") == "fh1.tu1" &&
            match(kTitleFm4, kContentTypeTitleUpdate, 0x26FF1101, fm4->size, "fm4 update") == "fm4.tu8",
        "title updates: FM3's, Horizon's and FM4's found by their headers under any name");
  Check(match(kTitleFh1, kContentTypeTitleUpdate, 0x4000D145, fh1->size - 0x1000, "TU_other") == "-" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0x12345678, fh1->size, "TU_other") == "-" &&
            match(kTitleFh1, kContentTypeMarketplace, 0x4000D145, fh1->size, "TU_other") == "-" &&
            match(kTitleFm3, kContentTypeTitleUpdate, 0x4000D145, fh1->size, "TU_other") == "-",
        "title updates: another version (size), another disc's media id, not an update, another title: not the row");
  Check(fh1->file_name == "tu0000000c_00000000" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0, 1, "tu0000000c_00000000") == "fh1.tu1",
        "title updates: still found by the 360's file name (Horizon's: XboxUnity's name, the one players have)");
  // the same file under the World v4 dump's name (where our copy came from): no longer the row's name, found by its header
  Check(match(kTitleFh1, kContentTypeTitleUpdate, 0x4000D145, fh1->size, "tu00000001_00000000") == "fh1.tu1" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0, 1, "tu00000001_00000000") == "-",
        "title updates: Horizon's under the World v4 dump's name tu00000001_00000000 found by its header, not its name");
  // XboxUnity's updates for Horizon's other discs (other media ids, the same 15,728,640 bytes) and Xbox LIVE's 4 MB
  // package of the same update (another package; not supported) stay off the row
  Check(match(kTitleFh1, kContentTypeTitleUpdate, 0x2B7A1346, fh1->size, "tu00000007_00000000") == "-" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0x43C5F3C0, fh1->size, "tu0000000b_00000000") == "-" &&
            match(kTitleFh1, kContentTypeTitleUpdate, 0x4000D145, 4071424, "TU_16L62E9_000001G000000.00000000000GC") == "-",
        "title updates: Horizon's updates for other discs and Xbox LIVE's 4 MB package are not the row");

  // 2. The scan: a made-up FM3 update (a row of its size) as a renamed loose file, a zip entry under Xbox LIVE's name
  // (digits for an extension) and one named tu...; the same bytes as a .txt entry are not read. Another version (another
  // size) and an FM4 update setup doesn't know stay anonymous updates, each under its own game.
  const std::vector<uint8_t> tu = update(kTitleFm3, 0x0CC8C158, 0), other = update(kTitleFm3, 0x0CC8C158, 1),
                             fm4_other = update(kTitleFm4, 0x26FF1101, 2);
  std::ofstream(base / "inventory.json", std::ios::binary | std::ios::trunc)
      << R"({"schema": 1, "sources": [{"id": "fm3.tu4", "game": "fm3", "kind": "title_update", "display_name": "FM3 Title Update", "size": )"
      << tu.size() << R"(, "sha1": ")" << ToHex(Sha1::Of(tu.data(), tu.size()))
      << R"(", "title_id": "4D53084D", "media_id": "0CC8C158", "required": false, "file_name": "TU_16L622D_000000G000000.0000000000104"}]})";
  Inventory small;
  std::string err;
  Check(LoadInventory(base / "inventory.json", small, &err), "title updates: the made-up inventory " + err);
  write(base / "loose" / "renamed update", tu);
  WriteZip(base / "live.zip", {{"Forza Motorsport 3 (USA) (v4)/0CC8C158/TU_16L622D_000000G000000.0000000000104", tu, 8}}, false);
  WriteZip(base / "named.zip", {{"copy/tu_fm3.dat", tu, 0}}, false);
  WriteZip(base / "text.zip", {{"notes/update.txt", tu, 0}}, false);
  write(base / "other" / "TU_16L622D_000000G000000.0000000000103", other);
  write(base / "fm4" / "fm4 update.bin", fm4_other);
  auto scan = [&](const fs::path& p) {
    ScanResult r;
    ScanPaths({p}, small, r, nullptr, {});
    return r;
  };
  {
    const ScanResult loose = scan(base / "loose"), live = scan(base / "live.zip"), named = scan(base / "named.zip"),
                     text = scan(base / "text.zip");
    const FoundFile* a = loose.ForSource("fm3.tu4");
    const FoundFile* b = live.ForSource("fm3.tu4");
    const FoundFile* c = named.ForSource("fm3.tu4");
    Check(a && a->kind == FoundKind::kTitleUpdate && b && b->kind == FoundKind::kTitleUpdate &&
              b->member == "Forza Motorsport 3 (USA) (v4)/0CC8C158/TU_16L622D_000000G000000.0000000000104" && c &&
              c->member == "copy/tu_fm3.dat" && text.files.empty() && text.not_packages == 1,
          "title updates: FM3's found renamed, in a zip under Xbox LIVE's name and as tu_fm3.dat; a .txt entry not read");
    Check(a && FoundUpdateGame(small, *a) == "fm3", "found window: FM3's update counted under FM3");
  }
  {
    const ScanResult o = scan(base / "other"), f4 = scan(base / "fm4");
    Check(o.files.size() == 1 && o.files[0].kind == FoundKind::kTitleUpdate && o.files[0].source_id.empty() &&
              FoundUpdateGame(small, o.files[0]).empty() && f4.files.size() == 1 && f4.files[0].source_id.empty() &&
              FoundUpdateGame(small, f4.files[0]) == "fm4",
          "found window: FM3's update of another version (another size) not the row and not FM4's; an FM4 update setup "
          "doesn't know stays FM4's (Required game files)");
    FoundFile h, pack;
    h.kind = FoundKind::kTitleUpdate;
    h.source_id = "fh1.tu1";
    h.info.title_id = kTitleFh1;
    pack.kind = FoundKind::kKnownPackage;
    pack.source_id = "fh1.tu1";
    Check(FoundUpdateGame(inv, h) == "fh1" && FoundUpdateGame(inv, pack).empty(),
          "found window: Horizon's update counted under Forza Horizon; a file that isn't an update has no update game");
    Check(o.files.size() == 1 && o.files[0].update_row == "fm3.tu4" && o.files[0].update_older && f4.files.size() == 1 &&
              f4.files[0].update_row.empty(),
          "older updates: FM3's of another size for the row's disc named as an older update of the row (never its file)");
  }
  // Updates setup can't use, on the real rows (XboxUnity offers every update ever released): an older one for the
  // row's disc (its media id, another size), another edition's own (another media id); the right file wins.
  {
    write(base / "unusable" / "fm3 older", update(kTitleFm3, 0x0CC8C158, 0));                // not the size
    write(base / "unusable" / "fm4 older", update(kTitleFm4, 0x26FF1101, 0));                // not 0.0.4.8's size
    // the European disc's: not its final update's size, so an older one of its; the Japanese disc's own
    write(base / "unusable" / "tu00000009_00000000", update(kTitleFm4, 0x61D62D9F, 0));
    write(base / "unusable" / "tu0000000b_00000000", update(kTitleFm4, 0x633772A0, 0));
    write(base / "unusable" / "fh other disc", update(kTitleFh1, 0x2B7A1346, 0));            // another Horizon print's
    ScanResult u;
    ScanPaths({base / "unusable"}, inv, u, nullptr, {});
    auto file = [&](const char* name) -> const FoundFile* {
      for (const FoundFile& f : u.files) {
        if (f.path.filename() == name) return &f;
      }
      return nullptr;
    };
    const FoundFile *fo = file("fm3 older"), *f4o = file("fm4 older"), *eu = file("tu00000009_00000000"),
                    *jp = file("tu0000000b_00000000"), *fh = file("fh other disc");
    Check(fo && fo->update_row == "fm3.tu4" && fo->update_older && fo->source_id.empty() && f4o && f4o->update_row == "fm4.tu8" &&
              f4o->update_older && eu && eu->update_row == "fm4.tu8" && eu->update_older && jp && jp->update_row == "fm4.tu8" &&
              !jp->update_older && fh && fh->update_row == "fh1.tu1" &&
              !fh->update_older && !u.ForSource("fm3.tu4") && !u.ForSource("fm4.tu8") && !u.ForSource("fh1.tu1"),
          "older updates: FM3's, FM4's and FM4's European older ones, FM4's Japanese and another Horizon print's named; none "
          "is a row's file");
    Layout none;
    none.paths.user = base / "no-user";
    const ContentState s = ComputeState(inv, none, u);
    const SourceState *s3 = s.Find("fm3.tu4"), *s4 = s.Find("fm4.tu8"), *sh = s.Find("fh1.tu1");
    const InventorySource* eu_ed = inv.Disc1Edition(0x61D62D9F);
    Check(s3 && s3->older_update && s3->light == Light::kNotProvided && s4 && s4->older_update && s4->light == Light::kNotFound &&
              sh && !sh->older_update && sh->other_edition_update == 0x2B7A1346 && sh->light == Light::kNotProvided && eu_ed &&
              eu_ed->short_name == "European / Australian",
          "older updates: the rows say so, their lights unchanged (Not provided, FM4's Not found)");
    ScanResult only_eu, only_jp;
    ScanPaths({base / "unusable" / "tu00000009_00000000"}, inv, only_eu, nullptr, {});
    ScanPaths({base / "unusable" / "tu0000000b_00000000"}, inv, only_jp, nullptr, {});
    const ContentState e4_state = ComputeState(inv, none, only_eu);
    const SourceState* e4 = e4_state.Find("fm4.tu8");
    const ContentState j4_state = ComputeState(inv, none, only_jp);
    const SourceState* j4 = j4_state.Find("fm4.tu8");
    Check(e4 && e4->older_update && e4->older_edition_update == inv.UpdateEdition("fm4.tu8", 0x61D62D9F) && j4 &&
              !j4->older_update && j4->other_edition_update == 0x633772A0,
          "older updates: FM4's older European update: older; the Japanese disc's own: another edition's");
    FoundFile right;
    right.source_id = "fm3.tu4";
    right.kind = FoundKind::kTitleUpdate;
    right.path = base / "right";
    u.files.push_back(right);
    const SourceState* won = ComputeState(inv, none, u).Find("fm3.tu4");
    Check(won && !won->older_update && won->light == Light::kFound, "older updates: the right file found too: it wins, the row as normal");
  }

  // 3. The rows' lights (the real inventory, a made-up install).
  const std::vector<const InventoryTrack*> fm3_tracks = TracksUsingUpdate(inv, "fm3.tu4");
  Check(fm3_tracks.size() == 1 && fm3_tracks[0]->key == "positano" && TracksUsingUpdate(inv, "fh1.tu1").empty() &&
            CarsTitleUpdate(inv, "fh1") == fh1 && !CarsTitleUpdate(inv, "fm3") && !CarsTitleUpdate(inv, "fm4"),
        "title updates: FM3's read by Rally di Positano, Horizon's by Horizon's cars");
  if (fm3_tracks.size() != 1) return;
  Layout l;
  l.paths.user = base / "user";
  auto install_pack = [&](const std::string& package, const std::string& media) {
    const fs::path pkg = ContentStore(l) / "00000002" / package;
    std::error_code iec;
    fs::create_directories(pkg / "Media" / "DLCZips", iec);
    fs::create_directories(ContentStore(l) / "Headers" / "00000002", iec);
    std::ofstream(ContentStore(l) / "Headers" / "00000002" / (package + ".header")) << "h";
    if (!media.empty()) WriteZip(pkg / "Media" / "DLCZips" / "40_pri_65.zip", {{"media/cars/" + media + "/car.carbin", {1}, 0}}, false);
  };
  auto found = [&](std::initializer_list<const char*> ids) {
    ScanResult r;
    for (const char* id : ids) {
      FoundFile f;
      f.source_id = id;
      f.path = base / "found" / id;
      r.files.push_back(f);
    }
    return r;
  };
  {
    const ScanResult s = found({"fm3.disc1", "fm3.pack.0060", "fm3.tu4"});
    const SourceState* before = ComputeState(inv, l, s).Find("fm3.tu4");
    Check(before && before->light == Light::kFound && !before->applies_later,
          "FM3's update: found, Rally di Positano not installed yet: Found (used for it)");
    install_pack(fm3_tracks[0]->package, "");
    const SourceState* after = ComputeState(inv, l, s).Find("fm3.tu4");
    Check(after && after->light == Light::kInstalled, "FM3's update: Rally di Positano installed: Installed (not Found for good)");
    const SourceState* none = ComputeState(inv, l, found({"fm3.disc1", "fm3.pack.0060"})).Find("fm3.tu4");
    Check(none && none->light == Light::kNotProvided, "FM3's update: not found: Not provided");
  }
  // Horizon's: one of its cars (the inventory cut to that car alone, so nothing else of Horizon's is to convert)
  const InventoryPort* car = nullptr;
  const InventoryPort* fm3_car = nullptr;
  for (const InventoryPort& p : inv.ports) {
    if (!car && p.source == "fh1.disc" && p.install_default && p.bank_needs.empty()) car = &p;
    if (!fm3_car && p.source == "fm3.disc1" && p.install_default && p.bank_needs.empty()) fm3_car = &p;
  }
  Check(car && fm3_car, "Horizon's update: a Horizon disc car and an FM3 one");
  if (!car || !fm3_car) return;
  Inventory one = inv;
  std::erase_if(one.ports, [&](const InventoryPort& p) { return p.game == "fh1" && p.media != car->media; });
  // an install without a record reads as rev 1: the car at rev 1 here, so a raised rev doesn't make it an update
  for (InventoryPort& p : one.ports) {
    if (p.media == car->media) p.rev = 1;
  }
  install_pack(car->package, car->media);
  const fs::path record = PortsRecordPath(l);
  const ScanResult hz = found({"fh1.disc", "fh1.tu1"});
  auto light = [&](const Inventory& i, const ScanResult& s) {
    const ContentState st = ComputeState(i, l, s);
    const SourceState* ss = st.Find("fh1.tu1");
    return ss ? std::make_pair(ss->light, ss->applies_later) : std::make_pair(Light::kNotFound, false);
  };
  Check(light(one, hz) == std::make_pair(Light::kFound, true),
        "Horizon's update: its car installed with no record of it: Found, used when the cars are next converted");
  std::string werr;
  Check(RecordInstalled(record, {{car->package, car->rev}}, {}, {{car->package, true}, {"4d530910480000aa", true}}, &werr) &&
            LoadPortsRecord(record).TitleUpdate(car->package) == 1 && LoadPortsRecord(record).TitleUpdate("4d530910480000aa") == -1 &&
            light(one, hz) == std::make_pair(Light::kInstalled, false),
        "Horizon's update: its car converted with it: Installed (an update named for a package not installed now not recorded) " + werr);
  Check(light(one, found({"fh1.disc"})) == std::make_pair(Light::kNotProvided, false), "Horizon's update: not found: Not provided");
  RecordInstalled(record, {{car->package, car->rev}}, {}, {{car->package, false}}, &werr);
  Check(LoadPortsRecord(record).TitleUpdate(car->package) == 0 && light(one, hz) == std::make_pair(Light::kFound, true),
        "Horizon's update: its car converted without it: Found, used when the cars are next converted");
  // a second Horizon car not installed yet: the coming install converts it with the update
  Inventory two = inv;
  const InventoryPort* second = nullptr;
  for (const InventoryPort& p : inv.ports) {
    if (!second && p.source == "fh1.disc" && p.install_default && p.bank_needs.empty() && &p != car) second = &p;
  }
  if (second) {
    std::erase_if(two.ports, [&](const InventoryPort& p) { return p.game == "fh1" && p.media != car->media && p.media != second->media; });
    Check(light(two, hz) == std::make_pair(Light::kFound, false), "Horizon's update: a car still to convert: Found, used for it");
  }
  // the record of an install: Horizon's cars with or without it, other games' cars left out
  {
    ConvertPlan plan;
    plan.cars = {car, fm3_car};
    const std::vector<std::string> both = {car->media, fm3_car->media};
    const std::map<std::string, bool> with = CarTitleUpdates(inv, ComputeState(one, l, hz), plan, both),
                                      without = CarTitleUpdates(inv, ComputeState(one, l, found({"fh1.disc"})), plan, both);
    Check(with.size() == 1 && with.count(car->package) && with.at(car->package) && without.size() == 1 && !without.at(car->package),
          "record: a Horizon car converted with or without Horizon's update; FM3's car (its update feeds no car) left out");
  }
  std::ofstream(record, std::ios::binary | std::ios::trunc)
      << R"({"packages": {"4d530910480004fa": 2}, "title_update": {"4d530910480004fa": "with", "4D530910480004FB": "without", "4d530910480004fc": "yes"}})";
  Check(LoadPortsRecord(record).TitleUpdate("4D530910480004FA") == 1 && LoadPortsRecord(record).TitleUpdate("4d530910480004fb") == 0 &&
            LoadPortsRecord(record).TitleUpdate("4d530910480004fc") == -1,
        "record: read case-blind; a value other than with / without is no record");
  Check(ForgetInstalled(record, {"4d530910480004fa"}, &werr) && LoadPortsRecord(record).TitleUpdate("4d530910480004fa") == -1 &&
            LoadPortsRecord(record).TitleUpdate("4d530910480004fb") == 0,
        "record: a removed package's entry dropped");
  // written and read back with the other fields (the file stays one JSON object)
  RecordInstalled(record, {{"4d530910480004fd", 3}}, {{"4d530910480004fd", true}}, {{"4d530910480004fd", true}}, &werr);
  const PortsRecord back = LoadPortsRecord(record);
  Check(back.Rev("4d530910480004fd") == 3 && back.OwnSound("4d530910480004fd") == 1 && back.TitleUpdate("4d530910480004fd") == 1 &&
            back.TitleUpdate("4d530910480004fb") == 0,
        "record: the revision, engine sound and title update written together " + werr);
  fs::remove_all(base, ec);
}

// The packs folder (fm4setup/packs_move.h): where the shared content store lives, and moving it with the
// setting switched only once a complete copy is in place; a move stopped at each step finished or undone at the next
// start; too little space, a cancel, a folder with packs in it and a drive that isn't connected change nothing; the
// uninstaller removes only FM4ever's entries in a packs folder.
static void PacksMoveTests(const fs::path& scratch) {
  std::error_code ec;
  const fs::path base = scratch / "packs move";
  fs::remove_all(base, ec);
  const fs::path exe = base / "install";
  fs::create_directories(exe, ec);
  // A normal install whose data folder is in the scratch: LOCALAPPDATA (XDG_DATA_HOME) pointed there for these checks,
  // put back at their end. Never the real %LOCALAPPDATA%\FM4ever.
  const fs::path appdata = base / "appdata";
#ifdef _WIN32
  const wchar_t* was = _wgetenv(L"LOCALAPPDATA");
  const std::wstring old_env = was ? was : L"";
  _wputenv_s(L"LOCALAPPDATA", appdata.wstring().c_str());
#else
  const char* was = std::getenv("XDG_DATA_HOME");
  const std::string old_env = was ? was : "";
  const bool had_env = was != nullptr;
  setenv("XDG_DATA_HOME", appdata.c_str(), 1);
#endif
  struct PutBack {
    std::function<void()> f;
    ~PutBack() { f(); }
  } put_back{[&] {
#ifdef _WIN32
    _wputenv_s(L"LOCALAPPDATA", old_env.c_str());
#else
    if (had_env) setenv("XDG_DATA_HOME", old_env.c_str(), 1);
    else unsetenv("XDG_DATA_HOME");
#endif
  }};
  if (NormalDataRoot() != appdata / kDataFolderName) {
    Check(false, "packs: the data folder isn't the scratch's: not run");
    return;
  }
  const fs::path toml = exe / "fm4.user.toml";
  auto put = [](const fs::path& p, const std::string& text) {
    std::error_code e;
    fs::create_directories(p.parent_path(), e);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
  };
  auto read = [](const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  };
  // A made-up store: two packs (one with a 3 MB file), their headers, the paint table, setup's staging; a profile.
  const fs::path user = appdata / kDataFolderName / "user";
  std::map<std::string, std::string> store_files = {
      {"0000000000000000/4D530910/00000002/4d53091000000001/Media/DLCZips/a_pri_65.zip", std::string(3 << 20, 'a')},
      {"0000000000000000/4D530910/00000002/4d53091048000614/Media/DLCZips/b_pri_65.zip", "car b"},
      {"0000000000000000/4D530910/00000002/4d53091048000614/Media/4614.puboffer", " \r\n"},
      {"0000000000000000/4D530910/Headers/00000002/4d53091000000001.header", "hdr 1"},
      {"0000000000000000/4D530910/Headers/00000002/4d53091048000614.header", "hdr 2"},
      {"fm4_port_paints.tsv", "paints\n"}};
  auto make_store = [&](const fs::path& root) {
    for (const auto& [rel, text] : store_files) put(root / PathFromUtf8(rel), text);
  };
  auto store_at = [&](const fs::path& root) {
    for (const auto& [rel, text] : store_files) {
      if (read(root / PathFromUtf8(rel)) != text) return false;
    }
    return true;
  };
  auto none_at = [&](const fs::path& root) {
    std::error_code e;
    return !fs::exists(root / "0000000000000000", e) && !fs::exists(root / "fm4_port_paints.tsv", e) &&
           !fs::exists(root / "0000000000000000.fm4move", e) && !fs::exists(root / "fm4_port_paints.tsv.fm4move", e);
  };
  make_store(user);
  put(user / "fm4_convert" / "out" / "x.bin", "staging");
  put(user / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile", "my career");
  put(toml, "user_xuid = \"E000123456789ABC\"\n# hand\nfm4_fov_hood = 75\n");
  const fs::path journal = user / kPacksMoveJournal;
  auto layout_now = [&] { return ResolveLayout(exe); };
  auto setting_line = [&] {
    const std::string t = read(toml);
    const size_t at = t.find("fm4_content_root");
    return at == std::string::npos ? std::string() : t.substr(at, t.find('\n', at) - at);
  };
  auto others_kept = [&] {
    const std::string t = read(toml);
    return t.find("user_xuid = \"E000123456789ABC\"") != std::string::npos && t.find("# hand") != std::string::npos &&
           t.find("fm4_fov_hood = 75") != std::string::npos &&
           read(user / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile") == "my career";
  };
  std::atomic<bool> no_cancel{false};

  Layout l = layout_now();
  Check(l.paths.content == l.paths.user && !PacksFolderMissing(l) && CurrentPacksChoice(l) == PacksChoice::kWithSaves &&
            ContentStore(l) == LongPath(user) / "0000000000000000" / "4D530910",
        "packs: by default the packs folder is the user folder");
  // The choices' folders.
  const fs::path other = base / "drive2";
  Check(PacksTargetFor(l, PacksChoice::kNextToGame).folder == exe / kPacksNextToGame &&
            PacksTargetFor(l, PacksChoice::kNextToGame).setting == kPacksNextToGame &&
            PacksTargetFor(l, PacksChoice::kWithSaves).setting.empty() &&
            PacksTargetFor(l, PacksChoice::kOther, other).folder == other / kPacksFolderName &&
            PacksTargetFor(l, PacksChoice::kOther, other / kPacksFolderName).folder == other / kPacksFolderName,
        "packs: the choices' folders (a picked folder gets an \"FM4ever Optional Content\" folder in it)");

  // Too little space (as between two drives): nothing changes.
  {
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    Check(plan.refused.empty() && plan.files == 6 && plan.bytes == (3u << 20) + 5 + 3 + 5 + 5 + 7,
          "packs: the plan counts what moves (" + std::to_string(plan.files) + " files, " + std::to_string(plan.bytes) +
              " bytes)");
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    hooks.free_override = 1 << 20;
    const PacksMoveResult r = MovePacks(l, toml, plan, no_cancel, nullptr, 2, &hooks);
    Check(!r.ok && r.error.find("enough space") != std::string::npos && store_at(user) && setting_line().empty() &&
              !fs::exists(journal, ec) && none_at(other / kPacksFolderName),
          "packs: too little space: refused before anything is copied, nothing changed (" + r.error + ")");
  }
  // A cancel before the switch: nothing changes, no copy left.
  {
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    std::atomic<bool> cancel{true};
    const PacksMoveResult r = MovePacks(l, toml, plan, cancel, nullptr, 2, &hooks);
    Check(!r.ok && r.cancelled && store_at(user) && setting_line().empty() && !fs::exists(journal, ec) &&
              none_at(other / kPacksFolderName) && !fs::exists(other / kPacksFolderName, ec),
          "packs: cancelled: the packs stay, the part copy and its folder go");
  }
  // Stopped half way through the copy (a crash): the next start undoes it.
  {
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    hooks.stop_at = 1;
    MovePacks(l, toml, plan, no_cancel, nullptr, 1, &hooks);
    const bool left = fs::exists(journal, ec) && fs::exists(other / kPacksFolderName / "0000000000000000.fm4move", ec);
    Check(left && store_at(user) && setting_line().empty() && !PacksFolderMissing(layout_now()),
          "packs: a copy stopped half way: the game still has every pack in the old place");
    const std::string said = RecoverPacksMove(layout_now(), toml);
    Check(said.find("undone") != std::string::npos && store_at(user) && setting_line().empty() &&
              !fs::exists(journal, ec) && none_at(other / kPacksFolderName),
          "packs: ... and the next start undoes it (" + said + ")");
  }
  // Stopped with the copy complete, before the switch: the next start finishes it.
  {
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    hooks.stop_at = 2;
    MovePacks(l, toml, plan, no_cancel, nullptr, 0, &hooks);
    Check(store_at(user) && setting_line().empty(), "packs: stopped with the copy complete: still the old place");
    const std::string said = RecoverPacksMove(layout_now(), toml);
    const Layout now = layout_now();
    Check(said.find("finished") != std::string::npos && store_at(other / kPacksFolderName) && none_at(user) &&
              now.paths.content == other / kPacksFolderName && !fs::exists(journal, ec) && others_kept() &&
              !fs::exists(user / "fm4_convert", ec),
          "packs: ... and the next start finishes it: switched, the old copy and setup's staging gone (" + said + ")");
  }
  // Back with the saves, the same drive: renamed, at once.
  {
    l = layout_now();
    Check(CurrentPacksChoice(l) == PacksChoice::kOther && ContentStore(l) == LongPath(other / kPacksFolderName) /
                                                                                 "0000000000000000" / "4D530910",
          "packs: the layout follows the setting (another folder)");
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kWithSaves));
    const PacksMoveResult r = MovePacks(l, toml, plan, no_cancel, nullptr);
    Check(r.ok && plan.same_drive && store_at(user) && setting_line() == "fm4_content_root = \"\"" &&
              !fs::exists(other / kPacksFolderName, ec) && !fs::exists(journal, ec) && others_kept() &&
              layout_now().paths.content == user,
          "packs: moved back with the saves by renaming; the empty packs folder goes, the other settings stay");
  }
  // Next to the game files, copied, all the way.
  {
    l = layout_now();
    std::vector<std::string> phases;
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kNextToGame));
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    const PacksMoveResult r = MovePacks(l, toml, plan, no_cancel, [&](const PacksMoveProgress& p) {
      if (phases.empty() || phases.back() != p.phase) phases.push_back(p.phase);
    }, 4, &hooks);
    const Layout now = layout_now();
    Check(r.ok && setting_line() == "fm4_content_root = \"Optional Content\"" && now.paths.content == exe / kPacksNextToGame &&
              CurrentPacksChoice(now) == PacksChoice::kNextToGame && store_at(exe / kPacksNextToGame) && none_at(user) &&
              others_kept() && !phases.empty() && phases.back() == "done",
          "packs: next to the game files (copied, 4 at once): a relative setting, everything there");
  }
  // Stopped after the switch: the old copy goes at the next start (copy back with the saves).
  {
    l = layout_now();
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kWithSaves));
    PacksMoveTestHooks hooks;
    hooks.force_copy = true;
    hooks.stop_at = 3;
    MovePacks(l, toml, plan, no_cancel, nullptr, 0, &hooks);
    Check(store_at(user) && store_at(exe / kPacksNextToGame) && layout_now().paths.content == user,
          "packs: stopped after the switch: the new place in use, the old copy still there");
    const std::string said = RecoverPacksMove(layout_now(), toml);
    Check(said.find("finished") != std::string::npos && store_at(user) && !fs::exists(exe / kPacksNextToGame, ec) &&
              !fs::exists(journal, ec),
          "packs: ... and the next start removes the old copy (" + said + ")");
  }
  // A rename stopped half way: the next start puts back what was renamed.
  {
    l = layout_now();
    fs::create_directories(other, ec);
    fs::rename(user / "0000000000000000", other / "0000000000000000", ec);
    put(journal, "state=rename\nmode=rename\nfrom=" + PathToUtf8(user) + "\nto=" + PathToUtf8(other) +
                     "\nfrom_setting=\nto_setting=" + PathToUtf8(other) + "\n");
    const std::string said = RecoverPacksMove(layout_now(), toml);
    Check(said.find("undone") != std::string::npos && store_at(user) && !fs::exists(other / "0000000000000000", ec) &&
              !fs::exists(journal, ec),
          "packs: a rename stopped part way is put back (" + said + ")");
  }
  // A folder with packs in it already, and the packs themselves: refused.
  {
    l = layout_now();
    put(other / kPacksFolderName / "0000000000000000" / "x", "someone's");
    const PacksMovePlan a = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    const PacksMovePlan b = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, user / "0000000000000000" / "4D530910"));
    const PacksMovePlan c = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kWithSaves));
    Check(a.refused.find("already has FM4ever's optional content") != std::string::npos && !b.refused.empty() &&
              c.refused == "The optional content is already there." &&
              read(other / kPacksFolderName / "0000000000000000" / "x") == "someone's",
          "packs: a folder with packs in it, a folder inside the packs and the same place are refused");
    fs::remove_all(other, ec);
  }
  // The packs' drive not connected: missing, the move refused; forgetting it goes back to the saves' folder.
  {
    const fs::path gone = base / "unplugged" / kPacksFolderName;
    std::string err;
    SetUserSetting(toml, kContentRootKey, TomlString(PathToUtf8(gone)), &err);
    l = layout_now();
    Check(PacksFolderMissing(l) && l.paths.content == gone &&
              PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kWithSaves)).refused.find("can't find") != std::string::npos,
          "packs: a packs folder that isn't there is missing; a move from it is refused");
    Check(ForgetPacksFolder(toml, &err) && !PacksFolderMissing(layout_now()) && layout_now().paths.content == user &&
              !fs::exists(base / "unplugged", ec),
          "packs: forgetting it goes back to the user folder, and makes nothing on the missing drive");
  }
  // A portable install keeps everything in its own folder: an fm4_content_root is ignored there.
  {
    std::string err;
    SetUserSetting(toml, kContentRootKey, TomlString(PathToUtf8(base / "unplugged" / kPacksFolderName)), &err);
    std::ofstream(exe / kPortableMarker) << "portable\n";
    const Layout pl = layout_now();
    Check(pl.paths.portable && pl.content_setting.empty() && !pl.content_ignored.empty() &&
              PacksFolder(pl) == exe / "user" && !PacksFolderMissing(pl) &&
              ContentStore(pl) == LongPath(exe / "user") / "0000000000000000" / "4D530910",
          "packs: a portable install ignores fm4_content_root: its own user folder");
    fs::remove(exe / kPortableMarker, ec);
    Check(ForgetPacksFolder(toml, &err) && layout_now().paths.content == user, "packs: back to a normal install");
  }
  // The uninstaller: FM4ever's entries in the packs folder go, the player's own file stays and so does the folder.
  {
    l = layout_now();
    const PacksMovePlan plan = PlanPacksMove(l, PacksTargetFor(l, PacksChoice::kOther, other));
    Check(MovePacks(l, toml, plan, no_cancel, nullptr).ok, "packs: moved to another folder for the uninstall");
    put(other / kPacksFolderName / "fm4_setup_staging" / "x.package", "half");
    put(other / kPacksFolderName / "my", "mine");
    l = layout_now();
    const UninstallPlan up = PlanUninstall(l);
    bool store_planned = false, notes_planned = false;
    for (const UninstallPart& p : up.remove) {
      store_planned = store_planned || (p.path == other / kPacksFolderName / "0000000000000000" && p.what == "Installed optional content");
      notes_planned = notes_planned || p.path.filename() == "my";
    }
    Check(up.refused.empty() && up.packs_folder == other / kPacksFolderName && store_planned && !notes_planned,
          "packs: the uninstall plans the packs folder's own entries only");
    const UninstallResult ur = RunUninstall(up, SavesChoice::kRemove, {}, base / "not-this-exe", nullptr);
    Check(ur.ok && none_at(other / kPacksFolderName) && !fs::exists(other / kPacksFolderName / "fm4_setup_staging", ec) &&
              read(other / kPacksFolderName / "my") == "mine",
          "packs: uninstalled: the packs and setup's staging gone, the player's file and its folder kept");
  }
  // The drive's kind (the mild warning): Linux's rule; Windows' scratch is a fixed drive.
  Check(LinuxDriveKind("/dev/mmcblk0p1", "ext4", "/run/media/deck/SD", -1) == DriveKind::kRemovable &&
            LinuxDriveKind("/dev/nvme0n1p8", "ext4", "/home", 0) == DriveKind::kLocal &&
            LinuxDriveKind("/dev/sdb1", "exfat", "/mnt/usb", 1) == DriveKind::kRemovable &&
            LinuxDriveKind("/dev/sdc1", "ext4", "/run/media/me/Games", 0) == DriveKind::kRemovable &&
            LinuxDriveKind("//nas/games", "cifs", "/mnt/nas", -1) == DriveKind::kNetwork &&
            LinuxDriveKind("nas:/export", "nfs4", "/mnt/nfs", -1) == DriveKind::kNetwork &&
            LinuxDriveKind("/dev/sda2", "btrfs", "/", 0) == DriveKind::kLocal,
        "packs: Linux drive kinds: an SD card, a USB stick, a network share; a local disk");
#ifdef _WIN32
  Check(DriveKindOf(scratch) == DriveKind::kLocal, "packs: the scratch folder's drive is a local one");
#endif
  // Setup's own log: the install's logs folder, but a --shots run's in its output folder (never the player's log).
  Check(SetupLogFolder(exe) == appdata / kDataFolderName / "logs" && SetupLogFolder(exe, base / "shots") == base / "shots",
        "setup log: an install's logs folder; a --shots run's own output folder");
  Check(!ReleasePathProblem("Optional Content/0000000000000000/x").empty(), "packs: an update never writes into Optional Content\\");
  fs::remove_all(base, ec);
}

extern "C" int fm4lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* out, size_t out_size, int window_bits,
                                 int32_t* stats, char* err, size_t err_size);

// The car fixes' step on a car whose shader settings change too (the Ferrari F50): on a game folder of its own with that one car's
// zip, made from the development tree's Disc 1 file (skipped without it).
static void CarFixesTests(const fs::path& repo, const fs::path& scratch) {
  const fs::path own = repo / "data" / "extracted" / "disc1" / "Media" / "cars" / "FER_F50_95.zip";
  std::error_code ec;
  if (!fs::is_regular_file(LongPath(own), ec)) {
    std::printf("      (the car fixes' settings: skipped, no Disc 1 car in the tree)\n");
    return;
  }
  const fs::path base = scratch / "car_fixes";
  fs::remove_all(LongPath(base), ec);
  auto bytes = [](const fs::path& p) {
    std::ifstream f(LongPath(p), std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
  };
  // the car's files, unpacked
  std::vector<ZipEntry> dir;
  std::string why;
  Check(ReadZipDirectory(LongPath(own), dir, &why), "car fixes: the F50's zip reads " + why);
  const std::vector<uint8_t> raw = bytes(own);
  std::map<std::string, std::vector<uint8_t>> car;
  for (const ZipEntry& e : dir) {
    if (e.name != "fer_f50_95.carbin" && e.name != "fer_f50_95_lod0.carbin" && e.name != "fer_f50_95_cockpit.carbin" && e.name != "shadersettings.xml") continue;
    const uint8_t* h = raw.data() + e.local_offset;
    const uint8_t* data = h + 30 + (h[26] | h[27] << 8) + (h[28] | h[29] << 8);
    std::vector<uint8_t> out(size_t(e.size));
    char err[256] = {};
    if (e.method == 0) {
      out.assign(data, data + e.size);
    } else {
      fm4lzx_decompress(data, size_t(e.compressed), out.data(), out.size(), 17, nullptr, err, sizeof err);
    }
    car[e.name] = std::move(out);
  }
  Check(car.size() == 4, "car fixes: the F50's three models and its settings");
  Layout layout;
  layout.paths.user = base / "user";
  layout.paths.game = base / "game";
  const fs::path zip = base / "game" / "Media" / "cars" / "FER_F50_95.zip";
  const fs::path made = CarFixesFolder(layout) / "Media" / "DLCZips" / "4010_pri_140.zip";
  auto put = [&](const std::map<std::string, std::vector<uint8_t>>& files) {
    std::vector<ZipIn> in;
    for (const auto& [n, d] : files) in.push_back({n, d, 0});
    fs::create_directories(LongPath(zip.parent_path()), ec);
    fs::remove(LongPath(zip), ec);
    return WriteZip(zip, in, false);
  };
  auto run = [&](CarFixesResult& r) {
    std::string err;
    r = {};
    return ApplyCarFixes(layout, &r, &err);
  };
  CarFixesResult r;
  Check(put(car) && run(r) && r.fixed == 1 && r.refused == 0 && r.changed, "car fixes: the F50 fixed, the package written");
  std::vector<ZipEntry> got;
  Check(ReadZipDirectory(LongPath(made), got, &why), "car fixes: the package's zip reads " + why);
  const std::vector<uint8_t> first = bytes(made);
  std::map<std::string, std::string> in_zip;
  for (const ZipEntry& e : got) {
    const uint8_t* h = first.data() + e.local_offset;
    const uint8_t* data = h + 30 + (h[26] | h[27] << 8) + (h[28] | h[29] << 8);
    in_zip[e.name] = std::string(reinterpret_cast<const char*>(data), size_t(e.size));
  }
  const std::string at = "media/cars/FER_F50_95/";
  Check(in_zip.size() == 6 && in_zip.count(at + "fer_f50_95.carbin") && in_zip.count(at + "fer_f50_95_cockpit.carbin") &&
            in_zip.count(at + "shadersettings.xml") && in_zip.count(at + "colorshadersettings1.xml") &&
            in_zip.count(at + "colorshadersettings2.xml") && in_zip.count(at + "colorshadersettings4.xml"),
        "car fixes: two models, the car's settings and those of colors 1, 2 and 4, none for the yellow one");
  {
    const std::string was(car["shadersettings.xml"].begin(), car["shadersettings.xml"].end()), now = in_zip[at + "shadersettings.xml"];
    const std::string tail = "</ShaderSettings>\r\n";
    const size_t cut = was.size() - tail.size();
    Check(was.size() > tail.size() && was.compare(cut, tail.size(), tail) == 0 && now.compare(0, cut, was, 0, cut) == 0 &&
              now.size() > was.size() && now.compare(now.size() - tail.size(), tail.size(), tail) == 0 &&
              now.find("<cockpit_stitching>", cut) != std::string::npos && now.find("<matte>", cut) != std::string::npos,
          "car fixes: the player's own settings kept to the byte, the two new blocks at the end");
    Check(in_zip[at + "colorshadersettings1.xml"] == in_zip[at + "colorshadersettings4.xml"] &&
              in_zip[at + "colorshadersettings1.xml"].find("0.500000") != std::string::npos &&
              in_zip[at + "colorshadersettings2.xml"].find("0.280000") != std::string::npos,
          "car fixes: the red of colors 1 and 4, the darker one of color 2");
  }
  const auto time = fs::last_write_time(LongPath(made), ec);
  Check(run(r) && r.fixed == 1 && !r.changed && bytes(made) == first && fs::last_write_time(LongPath(made), ec) == time,
        "car fixes: a second run writes nothing");
  // a changed source: the car left as FM4 has it, nothing of it in the package; the right one brings the same package back
  auto refused = [&](const std::map<std::string, std::vector<uint8_t>>& files, const std::string& named, const std::string& what) {
    const bool ok = put(files) && run(r);
    Check(ok && r.fixed == 0 && r.refused == 1 && r.changed && !fs::exists(LongPath(CarFixesFolder(layout)), ec) &&
              !fs::exists(LongPath(CarFixesHeader(layout)), ec) && r.lines.size() > 0 &&
              std::any_of(r.lines.begin(), r.lines.end(), [&](const std::string& l) { return l.find(named) != std::string::npos; }),
          "car fixes: refused whole, " + what);
    Check(put(car) && run(r) && r.fixed == 1 && r.changed && bytes(made) == first, "car fixes: the same package again after " + what);
  };
  auto other = car;
  other["shadersettings.xml"][40] ^= 1;
  refused(other, "shadersettings.xml", "changed settings");
  other = car;
  other.erase("shadersettings.xml");
  refused(other, "shadersettings.xml", "no settings");
  other = car;
  other["ColorShaderSettings2.xml"] = {'<', 'a', '/', '>'};
  refused(other, "colorshadersettings2.xml", "a color file FM4's own car doesn't have");
  other = car;
  other["fer_f50_95_cockpit.carbin"][5000] ^= 1;
  refused(other, "model files", "a changed cockpit model");
  std::string err;
  const std::vector<uint8_t> source = bytes(zip);
  Check(RemoveCarFixes(layout, &err) && !fs::exists(LongPath(CarFixesFolder(layout)), ec) && !fs::exists(LongPath(CarFixesHeader(layout)), ec) &&
            bytes(zip) == source,
        "car fixes: removed with the package, the player's own files untouched " + err);
  fs::remove_all(LongPath(base), ec);
}

int main(int argc, char** argv) {
  if (argc >= 5 && std::string(argv[1]) == "--measure") return Measure(argc, argv);
  if (argc >= 3 && std::string(argv[1]) == "--steam-account") {
    // fm4ever_setup_tests --steam-account <loginusers.vdf>: the account whose shortcuts setup would change.
    std::ifstream f(PathFromUtf8(argv[2]), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::printf("%u\n", MostRecentSteamAccount(text));
    return 0;
  }
  if (argc >= 2 && std::string(argv[1]) == "--steam-root") {
    // fm4ever_setup_tests --steam-root [<home>]: the Steam folder and shortcuts.vdf setup would use,
    // read only (Windows without <home>: from the registry). Nothing is written, Steam is not looked at.
    const fs::path home = argc >= 3 ? PathFromUtf8(argv[2]) : fs::path();
    SteamResult::Kind why = SteamResult::Kind::kAdded;
    const fs::path file = SteamShortcutsFile(home, &why);
    std::printf("Steam folder: %s\nshortcuts.vdf: %s\n", PathToUtf8(FindSteamRoot(home)).c_str(),
                file.empty() ? (why == SteamResult::Kind::kNoUser ? "(nobody signed in)" : "(no Steam)")
                             : PathToUtf8(file).c_str());
    return 0;
  }
  if (argc >= 3 && std::string(argv[1]) == "--vdf-check") {
    // fm4ever_setup_tests --vdf-check <shortcuts.vdf> [<out>]: reads a copy of a real file, writes it back (must be
    // the same bytes), lists its shortcuts; with <out>, writes it there with a test shortcut added.
    std::ifstream f(PathFromUtf8(argv[2]), std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    VdfNode vdf;
    std::string err;
    if (!ParseBinaryVdf(bytes, &vdf, &err)) {
      std::printf("not read: %s\n", err.c_str());
      return 1;
    }
    const bool same = WriteBinaryVdf(vdf) == bytes;
    std::printf("%zu bytes, %zu shortcuts, written back %s\n", bytes.size(), ShortcutCount(vdf),
                same ? "the same" : "DIFFERENT");
    for (size_t i = 0; i < ShortcutCount(vdf); ++i) {
      const VdfNode* e = ShortcutEntry(vdf, i);
      std::printf("  [%s] appid %u  %s  %s\n", e->key.c_str(), ShortcutEntryAppId(*e), e->Str("AppName").c_str(),
                  e->Str("exe").c_str());
    }
    if (argc >= 4) {
      ShortcutSpec spec;
      spec.exe = PathFromUtf8("/tmp/fm4ever-vdf-check/FM4ever");
      spec.start_dir = PathFromUtf8("/tmp/fm4ever-vdf-check");
      const uint32_t id = AddShortcut(vdf, spec);
      const std::vector<uint8_t> out = WriteBinaryVdf(vdf);
      std::ofstream(PathFromUtf8(argv[3]), std::ios::binary).write(reinterpret_cast<const char*>(out.data()),
                                                                    std::streamsize(out.size()));
      const bool prefix = out.size() > bytes.size() && bytes.size() >= 2 &&
                          std::equal(bytes.begin(), bytes.end() - 2, out.begin());
      std::printf("test shortcut %u added: %s, the file before it %s\n", id, argv[3], prefix ? "kept" : "CHANGED");
      return same && prefix ? 0 : 1;
    }
    return same ? 0 : 1;
  }
  if (argc >= 3 && std::string(argv[1]) == "--dlss-check") {
    // fm4ever_setup_tests --dlss-check <file>...: the DLSS line's verdict on each.
    for (int i = 2; i < argc; ++i) {
      const DlssFileCheck c = CheckDlssFile(PathFromUtf8(argv[i]));
      std::printf("%s\n  %s, %s\n  %s\n  %s\n", argv[i], VerdictName(c.verdict), c.label.c_str(),
                  c.problem.c_str(), c.detail.c_str());
    }
    return 0;
  }
  if (argc < 3) {
    std::printf("usage: fm4ever_setup_tests <repo root> <scratch folder> [--dlss]\n");
    return 2;
  }
  // One separator throughout: ctest passes "$ENV{TEMP}/fm4ever_setup_tests" (a forward slash), and the
  // path comparisons below would otherwise fail against what the scan records.
  const fs::path repo = PathFromUtf8(argv[1]).lexically_normal().make_preferred();
  const fs::path scratch = PathFromUtf8(argv[2]).lexically_normal().make_preferred();
  if (argc >= 4 && std::string(argv[3]) == "--steam") {  // the Steam shortcut's checks alone
    LinuxDesktopTests(scratch);
    SteamWindowsTests(scratch);
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  if (argc >= 4 && std::string(argv[3]) == "--game-code") {  // the game code's generator and clean retry alone
    GameCodeRetryTests(repo, scratch);
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  if (argc >= 4 && std::string(argv[3]) == "--packs") {  // the packs folder's checks alone
    PacksMoveTests(scratch);
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  if (argc >= 4 && std::string(argv[3]) == "--car-fixes") {  // the car fixes' step alone
    CarFixesTests(repo, scratch);
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  CarFixesTests(repo, scratch);
  JobTests();
  JobRuleTests(repo);
  if (argc >= 4 && std::string(argv[3]) == "--jobs") {  // the job budget's and pool's checks alone
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  DlssTests(repo, scratch);
  download_tests::NvidiaTests(repo, scratch);  // Download from NVIDIA
  if (argc >= 4 && std::string(argv[3]) == "--dlss") {  // the DLSS checks alone
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  ArcadeTests(repo, scratch);
  LinuxDesktopTests(scratch);
  SteamWindowsTests(scratch);
#ifdef _WIN32
  update_tests::Run(repo, scratch);
  download_tests::Run(repo, scratch);
#else
  // The update's and download's suites build Windows installs (bin\, the DLLs, the flat layout's move): Windows only.
  // Linux's own parts are linux_update_tests below.
  std::printf("      (the update and download suites: Windows only; the Linux update's checks follow)\n");
#endif
  linux_update_tests::Run(scratch);
  {
    // The game and setup agree on the game code (every platform).
    std::error_code gv_ec;
    const fs::path gv = scratch / "game_version";
    fs::remove_all(gv, gv_ec);
    fs::create_directories(gv, gv_ec);
    update_tests::GameVersionTests(gv);
    fs::remove_all(gv, gv_ec);
  }
  if (argc >= 4 && std::string(argv[3]) == "--arcade") {  // the arcade folder's checks alone
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }

  StudioKitTests(scratch);
  RoomKitsTests(scratch);
  if (argc >= 4 && std::string(argv[3]) == "--studio") {  // FM4ever's own homespaces' step alone
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  ArchiveSafetyTests(scratch);
  StringsPackRevTests(repo, scratch);
  PackReleaseTests(scratch);
  RelicensedTests(repo, scratch);
  XeniaSaveTests(scratch);
  SaveRestoreTests(scratch);
  PacksMoveTests(scratch);
  if (argc >= 4 && std::string(argv[3]) == "--saves") {  // up to the save checks
    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
  }
  GameCodeRetryTests(repo, scratch);

  // SHA-1 (FIPS 180 test vectors).
  Check(ToHex(Sha1::Of("abc", 3)) == "a9993e364706816aba3e25717850c26c9cd0d89d", "sha1 abc");
  {
    std::string m(1000000, 'a');
    Check(ToHex(Sha1::Of(m.data(), m.size())) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f",
          "sha1 million a");
  }

#ifndef _WIN32
  // Linux: the programs' names, where the game code goes, the process checks, drives, memory.
  {
    Check(std::string(kGameExeName) == "FM4ever" && std::string(kSetupExeName) == "FM4ever-Setup", "linux: the programs' names");
    Check(GameCodeFolder("/x/FM4ever") == fs::path("/x/FM4ever") && std::string(kGameModules[0].dll) == "fm4_game.so" &&
              std::string(kGameModules[2].dll) == "fm4_SpeechFacade_default.so",
          "linux: the game code beside FM4ever, as shared objects");
    std::error_code pe;
    const fs::path self = fs::read_symlink("/proc/self/exe", pe);
    Check(!pe && ProcessRunningFrom(self) && !ProcessRunningFrom(self, true),
          "linux: this program found running from its own file, and not when it is excluded (" + PathToUtf8(self) + ")");
    Check(!ProcessRunningFrom(self.parent_path() / "fm4-no-such-program"), "linux: a program that isn't running isn't found");
    Check(AnyProcessNamed(self.filename().string()) && !AnyProcessNamed("fm4-no-such-program"), "linux: a process found by its name");
    Check(SameDrive(scratch, scratch / "not" / "made" / "yet") && !SameDrive(scratch, "/proc"),
          "linux: one file system (a folder not made yet counts as its parent's), and another");
    Check(AvailableMemory() > (64ull << 20) && GameBuildJobs() >= 1,
          "linux: available memory " + std::to_string(AvailableMemory() >> 20) + " MB, " + std::to_string(GameBuildJobs()) +
              " compilers at once");
    Check(!NormalDataRoot().empty(), "linux: the data folder " + PathToUtf8(NormalDataRoot()));
    std::printf("      linux: %s, CPU level %s\n", PathToUtf8(self).c_str(), CpuLevelName(HostCpuLevel()));
  }
#endif
  // JSON.
  {
    JsonValue v;
    std::string err;
    Check(ParseJson(R"({"a":[1,2.5,"xé"],"b":{"c":true,"d":null}})", v, &err) &&
              v.Find("a")->array.size() == 3 && v.Find("a")->array[2].string == "x\xC3\xA9" &&
              v.Find("b")->Bool("c"),
          "json parse");
    Check(!ParseJson("{\"a\":}", v, &err), "json rejects bad input");
  }

  // The update checker: versions, and GitHub's /releases/latest replies. No network.
  {
    bool ok = false;
    Check(CompareVersions("0.4.10", "0.4.9", &ok) == 1 && ok, "update: 0.4.10 is newer than 0.4.9 (numbers, not text)");
    Check(CompareVersions("v0.4.11", "0.4.10", &ok) == 1 && ok, "update: a leading v is allowed");
    Check(CompareVersions("V1.0", "0.9.99", &ok) == 1 && ok, "update: 1.0 > 0.9.99");
    Check(CompareVersions("0.4.10", "0.4.10", &ok) == 0 && ok, "update: the same version");
    Check(CompareVersions("0.4", "0.4.0", &ok) == 0 && ok, "update: 0.4 == 0.4.0");
    Check(CompareVersions("0.4.9", "0.4.10", &ok) == -1 && ok, "update: older");
    Check(CompareVersions("0.7.9.1", "0.7.9", &ok) == 1 && ok, "update: a hotfix's fourth part is newer");
    Check(CompareVersions("0.8.0", "0.7.9.1", &ok) == 1 && ok, "update: the next version is newer than a hotfix");
    // The first public release after the 0.4.x tester builds: newer than the last of them, the tag's "v0.7.0" too.
    Check(CompareVersions("0.7.0", "0.4.12", &ok) == 1 && ok, "update: 0.7.0 is newer than 0.4.12");
    Check(CompareVersions("v0.7.0", "0.4.12", &ok) == 1 && ok && CompareVersions("0.7", "0.7.0", &ok) == 0 && ok,
          "update: v0.7.0 > 0.4.12, 0.7 == 0.7.0");
    for (const char* bad : {"", "v", "0.4.10-beta", "0..4", ".4", "0.4.", "latest", "0.4.x", " 0.4.10", "1.2.3.4.5.6.7.8.9",
                            "0.4.1234567890", "vv0.4"}) {
      CompareVersions(bad, "0.4.10", &ok);
      Check(!ok, std::string("update: not a version: \"") + bad + "\"");
    }
    const std::string page = "https://github.com/fm4ever/fm4ever/releases";
    auto reply = [](const std::string& tag, bool draft = false, bool prerelease = false) {
      return "{\"url\":\"https://api.github.com/repos/fm4ever/fm4ever/releases/1\",\"html_url\":"
             "\"https://github.com/fm4ever/fm4ever/releases/tag/" + tag + "\",\"tag_name\":\"" + tag +
             "\",\"name\":\"FM4ever " + tag + "\",\"draft\":" + (draft ? "true" : "false") +
             ",\"prerelease\":" + (prerelease ? "true" : "false") +
             ",\"assets\":[],\"body\":\"Notes\\nwith \\\"quotes\\\"\"}";
    };
    using K = UpdateCheckResult::Kind;
    UpdateCheckResult r = EvaluateLatestRelease(reply("v0.4.11"), "0.4.10", page);
    Check(r.kind == K::kNewer && r.latest == "0.4.11" && r.page == page + "/tag/v0.4.11",
          "update: a newer release (its own page under the releases page)");
    r = EvaluateLatestRelease(reply("0.5.0"), "0.4.10", page);
    Check(r.kind == K::kNewer && r.latest == "0.5.0", "update: a newer release, tag without v");
    r = EvaluateLatestRelease(reply("v0.4.10"), "0.4.10", page);
    Check(r.kind == K::kUpToDate && r.latest == "0.4.10", "update: the same release: up to date");
    r = EvaluateLatestRelease(reply("v0.4.9"), "0.4.10", page);
    Check(r.kind == K::kUpToDate, "update: an older release: up to date");
    r = EvaluateLatestRelease(reply("v0.4.11-rc1"), "0.4.10", page);
    Check(r.kind == K::kNoAnswer, "update: an unparsable tag: no notice");
    r = EvaluateLatestRelease(reply("v0.5.0", false, true), "0.4.10", page);
    Check(r.kind == K::kNoAnswer, "update: a prerelease: no notice");
    r = EvaluateLatestRelease(reply("v0.5.0", true, false), "0.4.10", page);
    Check(r.kind == K::kNoAnswer, "update: a draft: no notice");
    r = EvaluateLatestRelease("{\"name\":\"no tag\",\"html_url\":\"https://github.com/x\"}", "0.4.10", page);
    Check(r.kind == K::kNoAnswer, "update: no tag_name: no notice");
    r = EvaluateLatestRelease("{\"tag_name\":5}", "0.4.10", page);
    Check(r.kind == K::kNoAnswer, "update: a tag that isn't a string: no notice");
    for (const char* garbage : {"", "<html>rate limited</html>", "{\"tag_name\":\"v0.5.0\"", "[\"v0.5.0\"]", "null",
                                "{\"message\":\"Not Found\",\"documentation_url\":\"https://docs.github.com\"}"}) {
      r = EvaluateLatestRelease(garbage, "0.4.10", page);
      Check(r.kind == K::kNoAnswer, std::string("update: garbage, no notice: ") + garbage);
    }
    r = EvaluateLatestRelease("{\"tag_name\":\"v0.5.0\"}", "0.4.10", page);
    Check(r.kind == K::kNewer && r.page == page, "update: no html_url: the releases page");
    r = EvaluateLatestRelease("{\"tag_name\":\"v0.5.0\",\"html_url\":\"https://example.com/fm4ever/releases/x\"}",
                              "0.4.10", page);
    Check(r.kind == K::kNewer && r.page == page, "update: a page elsewhere is never opened: the releases page");
    r = EvaluateLatestRelease("{\"tag_name\":\"v0.5.0\",\"html_url\":\"https://github.com/fm4ever/fm4ever/releases-evil/x\"}",
                              "0.4.10", page);
    Check(r.kind == K::kNewer && r.page == page, "update: a look-alike page prefix: the releases page");
    r = EvaluateLatestRelease(reply("v0.5.0"), "", page);
    Check(r.kind == K::kNoAnswer, "update: no version of its own: no notice");
    // The request itself refuses anything but https (nothing is sent; no name lookup); on Linux too, with or without
    // libcurl.
    const HttpsReply plain = HttpsGet("http://example.invalid/", "FM4ever-Setup", "", 1000);
    Check(!plain.ok && !plain.error.empty(), "update: http:// is refused (" + plain.error + ")");
    CurlTransportTests();
  }

  // The inventory.
  Inventory inv;
  std::string err;
  const bool loaded = LoadInventory(repo / "content" / "inventory.json", inv, &err);
  Check(loaded, "inventory loads " + err);
  // Ported the 9 pending; added Forza Horizon 2 Presents Fast & Furious (a source, 9 cars); FM3's Ultimate Collection Disc 1 (a source); FM1's disc (a source);
  // Forza Motorsport (2023)'s folder and its Mid-engine Madness Launch Pack (two sources, 7 cars); its Hypercar Royalty
  // Car Pack (a source, 7 cars)
  Check(inv.sources.size() == 79 && inv.ports.size() == 192 && inv.pending.size() == 0,
        "inventory counts: " + std::to_string(inv.sources.size()) + " sources, " +
            std::to_string(inv.ports.size()) + " ports, " + std::to_string(inv.pending.size()) + " pending");
  // The January Jalopnik Pack's second release: its SHA-1 and content id, its list the row's with two files
  // changed; no other pack has one.
  {
    const InventorySource* jan = inv.Find("fm4.pack.27");
    size_t same = 0, others = 0;
    if (jan && jan->other_releases.size() == 1 && jan->other_releases[0].files.size() == jan->files.size()) {
      for (size_t i = 0; i < jan->files.size(); ++i) {
        const PackFile &a = jan->files[i], &b = jan->other_releases[0].files[i];
        same += a.path == b.path && a.size == b.size && a.sha1 == b.sha1;
      }
    }
    for (const InventorySource& s : inv.sources) others += s.id != "fm4.pack.27" && !s.other_releases.empty();
    // a download's file name is its content id: 40 hex digits and "4D" (FH1's January Recaro pack lacked the "D")
    size_t short_names = 0;
    for (const InventorySource& s : inv.sources) {
      if (s.kind == "dlc" && s.content_id.size() != 16) {
        short_names += s.content_id.size() != 42 || s.file_name != s.content_id || s.content_id.substr(40) != "4D";
      }
    }
    Check(short_names == 0, "inventory: every download named by its 42-character content id (" +
                                std::to_string(short_names) + " not)");
    Check(jan && jan->other_releases.size() == 1 &&
              jan->other_releases[0].content_id == "062414787A814070FA177E1C472BA36D3884B1134D" &&
              jan->KnownPackageSha1("7dc079f8f33b8169b8b9d60c82cb69ec0dd90741") &&
              jan->KnownPackageSha1("5a284009ef5daeb9a087583424f8d548b2c8637a") && jan->files.size() == 14 &&
              same == 12 && others == 0,
          "inventory: the January Jalopnik Pack's second release (" + std::to_string(same) + " of its files the row's)");
  }
  {
    auto needs = ComputePackNeeds(inv);
    // Porsche: 7 for an engine bank, 5 more for their FM4 sibling's files (the
    // no-packs test), the 7 cars of FM2023's Mid-engine Madness Launch Pack (the
    // Cayman GTS's donor; the pack is all or nothing) and the 7 of its Hypercar
    // Royalty pack (the 918 Spyder's make: FM4's Porsche make is the pack's)
    Check(NeededByText(needs["fm4.pack.34"]) == "Needed by 26 ported cars, used by 4 more",
          "needed by: Porsche (" + NeededByText(needs["fm4.pack.34"]) + ")");
    // (the November Speed Pack: 7 earlier ports, now 14; the February pack: 7, used by 6 earlier ones)
    Check(NeededByText(needs["fm4.pack.25"]) == "Needed by 14 ported cars, used by 6 more" &&
              NeededByText(needs["fm4.pack.29"]) == "Needed by 7 ported cars, used by 6 more",
          "needed by: November Speed Pack and February American Le Mans Series Pack (the launch pack's AMG ONE: donor, engine template; " +
              NeededByText(needs["fm4.pack.25"]) + " / " + NeededByText(needs["fm4.pack.29"]) + ")");
    Check(NeededByText(needs["fm4.pack.37"]) == "Needed by 4 ported cars", "needed by: July");
    // (one more needs Alpinestars, one more can use Pirelli)
    Check(NeededByText(needs["fm4.pack.31"]) == "Needed by 2 ported cars",
          "needed by: Alpinestars (" + NeededByText(needs["fm4.pack.31"]) + ")");
    Check(NeededByText(needs["fm4.pack.30"]) == "Used by 7 ported cars",
          "needed by: Pirelli (" + NeededByText(needs["fm4.pack.30"]) + ")");
  }

  // Which cars a conversion takes: default-on ones whose source is found and ticked, not those
  // waiting for an FM4 pack; and the converter's progress lines.
  {
    ContentState st;
    for (const InventorySource& s : inv.sources) {
      SourceState ss;
      ss.src = &s;
      ss.light = s.game == "fm4" ? Light::kInstalled : Light::kFound;
      ss.found = s.game == "fm4" ? fs::path() : fs::path("found");
      st.sources.push_back(ss);
    }
    size_t defaults = 0;
    for (const InventoryPort& p : inv.ports) defaults += p.install_default ? 1 : 0;
    const ConvertPlan all = PlanConversion(inv, st, {});
    Check(all.cars.size() == defaults && all.games.size() == 5,  // fm3, fh1, fh2, fh2ff, fm2023
          "convert plan: every default car (" + std::to_string(all.cars.size()) + " of " + std::to_string(defaults) + ")");
    size_t porsche = 0;
    for (const InventoryPort& p : inv.ports) {
      porsche += p.install_default && std::any_of(p.bank_needs.begin(), p.bank_needs.end(), [](const BankNeed& n) {
                   return n.any_of.size() == 1 && n.any_of[0] == "fm4.pack.34";
                 });
    }
    for (SourceState& ss : st.sources) {
      if (ss.src->id == "fm4.pack.34") ss.light = Light::kNotFound;
    }
    const ConvertPlan waiting = PlanConversion(inv, st, {});
    Check(porsche > 0 && waiting.cars.size() == defaults - porsche, "convert plan: cars waiting for an FM4 pack stay out");
    const ConvertPlan unticked = PlanConversion(inv, st, {"fh2.disc"});
    Check(unticked.cars.size() < waiting.cars.size() && !unticked.games.count("fh2"), "convert plan: an unticked source");
    // a pack's / download's cars without their game's disc: not offered (the disc's own cars neither)
    {
      ContentState nodisc = st;
      for (SourceState& ss : nodisc.sources) {
        if (ss.src->id == "fm3.disc1" || ss.src->id == "fh1.disc") ss.found.clear(), ss.light = Light::kNotProvided;
      }
      const ConvertPlan plan = PlanConversion(inv, nodisc, {});
      // (the two Horizon 2 games: a disc and a download, each its own source and nothing else; FM2023's packs wait for
      // the Porsche Expansion Pack, not found since the check above)
      const bool only_fh2 = std::all_of(plan.cars.begin(), plan.cars.end(), [](const InventoryPort* p) {
        return p->game == "fh2" || p->game == "fh2ff";
      });
      std::string games;
      for (const std::string& g : plan.games) games += g + " ";
      Check(!plan.cars.empty() && only_fh2 && plan.games.size() == 2,
            "convert plan: pack and download cars wait for their game's disc (" + games + ")");
    }
    // The ported FM3 tracks: each offered on the row of the source it comes from, built when
    // every source it reads is found (FM3 Disc 1 for all), never with a source missing (finding 23).
    {
      Check(inv.tracks.size() == 6 && inv.tracks[4].key == "crownjewel" && inv.tracks[4].builder == "fm3cut" &&
                inv.tracks.back().key == "tokyo" && inv.tracks.back().builder == "fm1env",
            "tracks: 4 ported FM3 tracks, Montserrat's FM3 scenery (fm3cut.py) and FM1's Tokyo Circuit (fm1env.py) in the inventory (" + std::to_string(inv.tracks.size()) + ")");
      const InventorySource* fm1 = inv.Find("fm1.disc");
      Check(fm1 && fm1->title_id == kTitleFm1 && fm1->files.size() == 5 && fm1->crc32 == 0x00B6252B && IsPortSourceRow(*fm1) &&
                fm1->track_names == std::vector<std::string>{"Tokyo Circuit"} && !inv.tracks.back().scenery() &&
                inv.tracks.back().game == "fm1" && !inv.tracks.back().note.empty() && inv.tracks.front().game == "fm3" &&
                std::string(GameName("fm1")) == "Forza Motorsport" && GameTitleId("fm1") == kTitleFm1,
            "tracks: FM1's disc row: its title id, five files and CRC-32, Tokyo Circuit named on it, a track and not scenery");
      auto names = [&](const char* id) {
        const InventorySource* s = inv.Find(id);
        return s ? s->track_names : std::vector<std::string>{};
      };
      const InventorySource* ml = inv.Find("fm3.dl.MotorsportLegends");
      Check(names("fm3.disc1") == std::vector<std::string>{"New York Circuit", "Le Mans - Bugatti Circuit"} &&
                inv.Find("fm3.disc1")->scenery_names == std::vector<std::string>{"Montserrat's FM3 scenery"} &&
                names("fm3.pack.0060") == std::vector<std::string>{"Rally di Positano"} &&
                names("fm3.dl.MotorsportLegends") == std::vector<std::string>{"Sidewinder Proving Grounds"} && ml &&
                IsPortSourceRow(*ml),
            "tracks: named on their rows (Disc 1: New York, Le Mans Bugatti, and Montserrat's scenery apart; Road Racing: Rally di Positano; "
            "Motorsport Legends: Sidewinder)");
      // FM3's own counts are not what FM4ever installs: no row shows them (the rows said "29 tracks", "36 tracks")
      int fm3_counts = 0;
      for (const InventorySource& s : inv.sources) fm3_counts += s.game == "fm3" && (s.tracks || s.cars);
      Check(fm3_counts == 0, "tracks: no FM3 row counts FM3's own cars or tracks (" + std::to_string(fm3_counts) + ")");
      auto keys = [](const ConvertPlan& p) {
        std::string k;
        for (const InventoryTrack* t : p.tracks) k += (k.empty() ? "" : ",") + t->key;
        return k;
      };
      const ConvertPlan all = PlanConversion(inv, st, {});
      // installed: 916 MB with the LZX zips (2.1 GB stored); the build folder's room stays the stored measure
      Check(keys(all) == "newyork,lemansbugatti,positano,sidewinder,crownjewel,tokyo" && all.track_install_bytes > 900000000ull &&
                all.track_install_bytes < 1000000000ull && all.track_stage_bytes > 2 * 645428489ull,
            "tracks: all six with every source found (" + keys(all) + ")");
      // Sidewinder from either pack: the Motorsport Legends pack or the Ultimate Collection's Forza
      // Ultimate Track Pack, named on both rows
      Check(names("fm3.pack.0045") == std::vector<std::string>{"Sidewinder Proving Grounds"} &&
                IsPortSourceRow(*inv.Find("fm3.pack.0045")),
            "tracks: Sidewinder named on the Forza Ultimate Track Pack's row too");
      ContentState no_ml = st;
      for (SourceState& ss : no_ml.sources) {
        if (ss.src->id == "fm3.dl.MotorsportLegends") ss.found.clear(), ss.light = Light::kNotProvided;
      }
      Check(keys(PlanConversion(inv, no_ml, {})) == "newyork,lemansbugatti,positano,sidewinder,crownjewel,tokyo",
            "tracks: no Motorsport Legends pack, Sidewinder from the Forza Ultimate Track Pack");
      Check(keys(PlanConversion(inv, no_ml, {"fm3.pack.0045"})) == "newyork,lemansbugatti,positano,crownjewel,tokyo",
            "tracks: no Motorsport Legends pack and the Track Pack unticked, no Sidewinder");
      Check(keys(PlanConversion(inv, st, {"fm3.dl.MotorsportLegends"})).find("sidewinder") != std::string::npos,
            "tracks: one of Sidewinder's two rows unticked, the other offers it");
      for (SourceState& ss : no_ml.sources) {
        if (ss.src->id == "fm3.pack.0045") ss.found.clear(), ss.light = Light::kNotProvided;
      }
      Check(keys(PlanConversion(inv, no_ml, {})) == "newyork,lemansbugatti,positano,crownjewel,tokyo",
            "tracks: neither Sidewinder pack, no Sidewinder");
      // Rally di Positano needs title update 4's cameras: the update, or the Ultimate
      // Collection's copy of the pack that carries them; never the original pack's pre-update cameras
      {
        ContentState no_tu = st;
        for (SourceState& ss : no_tu.sources) {
          if (ss.src->id == "fm3.tu4" || ss.src->id == "fm3.pack.0060.uc") ss.found.clear(), ss.light = Light::kNotProvided;
        }
        Check(keys(PlanConversion(inv, no_tu, {})) == "newyork,lemansbugatti,sidewinder,crownjewel,tokyo",
              "tracks: the original Road Racing Track Pack without the title update, no Rally di Positano");
        ContentState no_tu_st = no_tu;
        Layout empty;
        empty.paths.user = scratch / "tracks-state-none";
        ComputeTrackState(inv, empty, no_tu_st);
        const SourceState* rr = no_tu_st.Find("fm3.pack.0060");
        Check(rr && rr->tracks_waiting == 1 && rr->tracks_waiting_needs && rr->tracks_waiting_for == "FM3's Title Update",
              "tracks: Rally di Positano's row says it needs FM3's title update");
        ContentState uc_no_tu = no_tu;
        for (SourceState& ss : uc_no_tu.sources) {
          if (ss.src->id == "fm3.pack.0060.uc") ss.found = "found", ss.light = Light::kFound;
        }
        Check(keys(PlanConversion(inv, uc_no_tu, {})) == "newyork,lemansbugatti,positano,sidewinder,crownjewel,tokyo",
              "tracks: the Ultimate Collection's copy of the pack without the title update, Rally di Positano offered");
        // The scan names the Ultimate Collection's package after the original (the same file name): its size says
        // which edition it is
        for (const bool uc_size : {true, false}) {
          ScanResult scan;
          FoundFile d1, rr;
          d1.source_id = "fm3.disc1";
          d1.path = scratch / "fm3 disc 1.iso";
          rr.source_id = "fm3.pack.0060";
          rr.path = scratch / "fm3 disc 2.iso";
          rr.in_image = true;
          rr.size = inv.Find(uc_size ? "fm3.pack.0060.uc" : "fm3.pack.0060")->size;
          scan.files = {d1, rr};
          Layout none;
          none.paths.user = scratch / "tracks-state-none";
          const ContentState s = ComputeState(inv, none, scan);
          const bool offered = keys(PlanConversion(inv, s, {})).find("positano") != std::string::npos;
          Check(s.Found("fm3.pack.0060.uc") == uc_size && offered == uc_size,
                std::string("tracks: a Road Racing Track Pack of the ") + (uc_size ? "Ultimate Collection's" : "original") +
                    " size, no title update: Rally di Positano " + (uc_size ? "offered" : "not offered"));
        }
      }
      ContentState no_disc = st;
      for (SourceState& ss : no_disc.sources) {
        // neither edition of it (FM3's Ultimate Collection Disc 1 is another)
        if (ss.src->id == "fm3.disc1" || ss.src->same_as == "fm3.disc1") ss.found.clear(), ss.light = Light::kNotProvided;
      }
      Check(keys(PlanConversion(inv, no_disc, {})) == "tokyo", "tracks: no FM3 Disc 1, no FM3 track (all read it); Tokyo Circuit reads none of FM3");
      {
        // A player with FM1's disc and no FM3 at all (and the other way round): the sources each needs, and no other
        ContentState no_fm3 = st;
        for (SourceState& ss : no_fm3.sources) {
          if (ss.src->game == "fm3") ss.found.clear(), ss.light = Light::kNotProvided;
        }
        const ConvertPlan p = PlanConversion(inv, no_fm3, {}), only = TracksOnly(p);
        const std::string j = ConvertSourcesJson(inv, no_fm3, Layout{}, only);
        Check(keys(p) == "tokyo" && only.games == std::set<std::string>{"fm1"} && j.find("\"id\": \"fm1.disc\"") != std::string::npos &&
                  j.find("\"id\": \"fm3.disc1\"") == std::string::npos && j.find("\"tracks\": [\"tokyo\"]") != std::string::npos &&
                  p.track_install_bytes == inv.tracks.back().size && p.track_stage_bytes > 2 * p.track_install_bytes,
              "tracks: FM1's disc and no FM3: Tokyo Circuit alone, from FM1's disc alone, its build folder counted");
        ContentState no_fm1 = st;
        for (SourceState& ss : no_fm1.sources) {
          if (ss.src->game == "fm1") ss.found.clear(), ss.light = Light::kNotProvided;
        }
        const ConvertPlan q = PlanConversion(inv, no_fm1, {});
        Check(keys(q) == "newyork,lemansbugatti,positano,sidewinder,crownjewel" && TracksOnly(q).games == std::set<std::string>{"fm3"} &&
                  ConvertSourcesJson(inv, no_fm1, Layout{}, TracksOnly(q)).find("\"id\": \"fm1.disc\"") == std::string::npos,
              "tracks: FM3 and no FM1 disc: the FM3 tracks as before, nothing of FM1");
        Check(keys(PlanConversion(inv, st, {"fm1.disc"})) == "newyork,lemansbugatti,positano,sidewinder,crownjewel",
              "tracks: FM1's row unticked, no Tokyo Circuit");
        ContentState in = st;
        in.installed_tracks = {"tokyo"};
        Check(keys(PlanConversion(inv, in, {})).find("tokyo") == std::string::npos, "tracks: Tokyo Circuit installed, not again");
      }
      // the Ultimate Collection's copy of the Road Racing Track Pack stands for the original
      ContentState uc = st;
      for (SourceState& ss : uc.sources) {
        if (ss.src->id == "fm3.pack.0060") ss.found.clear();
      }
      Check(keys(PlanConversion(inv, uc, {})).find("positano") == std::string::npos,
            "tracks: the row itself not found, its track not offered");
      Check(uc.Found("fm3.pack.0060"), "tracks: the Ultimate Collection's copy counts as the pack found");
      Check(keys(PlanConversion(inv, st, {"fm3.disc1"})) == "positano,sidewinder,tokyo", "tracks: an unticked row");
      ContentState done = st;
      done.installed_tracks = {"newyork", "positano"};
      Check(keys(PlanConversion(inv, done, {})) == "lemansbugatti,sidewinder,crownjewel,tokyo", "tracks: installed ones not again");
      // the four tracks installed, Montserrat's scenery not yet: it alone is to build (an install from before it)
      ContentState four = st;
      four.installed_tracks = {"newyork", "lemansbugatti", "positano", "sidewinder"};
      Check(keys(PlanConversion(inv, four, {})) == "crownjewel,tokyo", "tracks: the four installed, Montserrat's scenery and Tokyo still to build");
      const ConvertPlan t = TracksOnly(all);
      Layout l;
      const std::string json = ConvertSourcesJson(inv, st, l, t);
      Check(t.cars.empty() && t.games == std::set<std::string>{"fm1", "fm3"} &&
                json.find("\"tracks\": [\"newyork\", \"lemansbugatti\", \"positano\", \"sidewinder\", \"crownjewel\", \"tokyo\"]") != std::string::npos &&
                json.find("\"id\": \"fm3.dl.MotorsportLegends\"") != std::string::npos &&
                json.find("\"id\": \"fm1.disc\"") != std::string::npos &&
                json.find("\"id\": \"fh1.disc\"") == std::string::npos,
            "tracks: the track step's sources (FM3's and FM1's) and keys");
      // The lights: a track is installed when its package is in the content store
      Layout l2;
      l2.paths.user = scratch / "tracks-state";
      std::error_code tec;
      fs::remove_all(l2.paths.user, tec);
      fs::create_directories(ContentStore(l2) / "00000002" / "4d53091054001007", tec);
      fs::create_directories(ContentStore(l2) / "Headers" / "00000002", tec);
      std::ofstream(ContentStore(l2) / "Headers" / "00000002" / "4d53091054001007.header") << "h";
      ScanResult scan;
      FoundFile f;
      f.source_id = "fm3.disc1";
      f.path = scratch / "fm3 disc 1.iso";
      scan.files.push_back(f);
      const ContentState s2 = ComputeState(inv, l2, scan);
      const SourceState* d1 = s2.Find("fm3.disc1");
      const SourceState* sw = s2.Find("fm3.dl.MotorsportLegends");
      Check(d1 && d1->tracks_total == 3 && d1->scenery_total == 1 && s2.scenery_total == 1 && s2.scenery_installed == 0 &&
                d1->tracks_installed == 1 && d1->light == Light::kFound &&
                s2.installed_tracks == std::set<std::string>{"newyork"} && sw && sw->tracks_total == 1 &&
                sw->light == Light::kNotProvided && s2.tracks_total == 6 && s2.tracks_installed == 1,
            "tracks: lights from the content store (New York installed, Le Mans Bugatti to build, Sidewinder's "
            "pack not provided)");
      fs::remove_all(l2.paths.user, tec);
    }
    ConvertProgress cp;
    Check(ParseProgressLine(R"(@progress {"step": "build", "car": "ACU_42_NSX_02", "done": 3, "total": 163})", cp) &&
              cp.step == "build" && cp.car == "ACU_42_NSX_02" && cp.done == 3 && cp.total == 163 &&
              !ParseProgressLine("== ACU_42_NSX_02", cp),
          "convert: progress lines");
  }

  // Each port's revision, the record of what was installed
  // (<user>\fm4_ports.json), "to update", and that only those are converted again.
  {
    bool revs = true;
    for (const InventoryPort& p : inv.ports) revs = revs && p.rev >= 1 && p.package.rfind("4d53091048", 0) == 0;
    for (const InventoryTrack& t : inv.tracks) revs = revs && t.rev >= 1 && !t.package.empty();
    Check(revs, "revisions: every port has its package and a revision from 1, every track a revision");
    // the field as the inventory carries it: absent is 1, a number its value, anything else 1; the note kept
    const fs::path small = scratch / "rev-inventory.json";
    std::ofstream(small, std::ios::binary)
        << R"({"sources": [{"id": "x", "game": "fm3", "kind": "disc"}], "ports": [{"media": "A", "source": "x", "package": "4D530910480000AA"},)"
        << R"( {"media": "B", "source": "x", "rev": 3, "rev_note": "Its own dashboard."}, {"media": "C", "source": "x", "rev": "2"},)"
        << R"( {"media": "D", "source": "x", "rev": 0}], "track_ports": [{"key": "t", "source": "x", "rev": 2}, {"key": "u", "source": "x"}]})";
    Inventory si;
    std::string serr;
    Check(LoadInventory(small, si, &serr) && si.ports.size() == 4 && si.ports[0].rev == 1 && si.ports[0].package == "4d530910480000aa" &&
              si.ports[1].rev == 3 && si.ports[1].rev_note == "Its own dashboard." && si.ports[2].rev == 1 && si.ports[3].rev == 1 &&
              si.tracks.size() == 2 && si.tracks[0].rev == 2 && si.tracks[1].rev == 1,
          "revisions: read from the inventory (absent 1, a number, not a number 1, below 1 is 1) " + serr);

    // The record: none is every package at 1; written after installs, merged, case-blind; a damaged one is none.
    Layout lr;
    lr.paths.user = scratch / "ports-record";
    std::error_code rec;
    fs::remove_all(lr.paths.user, rec);
    const fs::path record = PortsRecordPath(lr);
    Check(record == lr.paths.user / "fm4_ports.json" && LoadPortsRecord(record).Rev("4d53091048000614") == 1,
          "record: <user>\\fm4_ports.json; no record: revision 1");
    std::string werr;
    Check(RecordInstalled(record, {{"4D53091048000614", 2}}, &werr) && RecordInstalled(record, {{"4d53091054001007", 3}}, &werr) &&
              LoadPortsRecord(record).Rev("4d53091048000614") == 2 && LoadPortsRecord(record).Rev("4D53091054001007") == 3 &&
              LoadPortsRecord(record).Rev("4d53091048000611") == 1 && !fs::exists(fs::path(record).concat(".new"), rec),
          "record: written after installs and merged, either case " + werr);
    Check(ForgetInstalled(record, {"4d53091054001007"}, &werr) && LoadPortsRecord(record).Rev("4d53091054001007") == 1 &&
              LoadPortsRecord(record).Rev("4d53091048000614") == 2,
          "record: a removed package's entry dropped");
    std::ofstream(record, std::ios::binary | std::ios::trunc) << "{\"packages\": {\"4d53091048000614\": ";
    Check(LoadPortsRecord(record).revs.empty(), "record: a damaged record counts as none (every package revision 1)");

    // A made-up install: content packages naming their cars as hzbatch.py's do (Media\DLCZips\*.zip with
    // media/cars/<MEDIA>/...), FM3 Disc 1 found, Fast & Furious's game not.
    Layout l;
    l.paths.user = scratch / "ports-state";
    fs::remove_all(l.paths.user, rec);
    auto install_pack = [&](const std::string& package, const std::string& media) {
      const fs::path pkg = ContentStore(l) / "00000002" / package;
      fs::create_directories(pkg / "Media" / "DLCZips", rec);
      fs::create_directories(ContentStore(l) / "Headers" / "00000002", rec);
      std::ofstream(ContentStore(l) / "Headers" / "00000002" / (package + ".header")) << "h";
      if (!media.empty()) WriteZip(pkg / "Media" / "DLCZips" / "40_pri_65.zip", {{"media/cars/" + media + "/car.carbin", {1}, 0}}, false);
    };
    const InventoryPort* behind_car = nullptr;  // installed, no record, its revision raised: to update
    const InventoryPort* current_car = nullptr;  // installed, recorded at its revision: current
    const InventoryPort* old_car = nullptr;      // installed, no record, revision 1: current
    const InventoryPort* new_car = nullptr;      // not installed: to install
    const InventoryPort* gone_car = nullptr;     // installed, its revision raised, its game not found: waiting
    for (const InventoryPort& p : inv.ports) {
      if (!p.install_default || !p.bank_needs.empty()) continue;
      if (p.source == "fm3.disc1") {
        const InventoryPort** slot = !behind_car ? &behind_car : !current_car ? &current_car : !old_car ? &old_car : !new_car ? &new_car : nullptr;
        if (slot) *slot = &p;
      }
      if (p.source == "fh2ff.disc" && !gone_car) gone_car = &p;
    }
    Check(behind_car && current_car && old_car && new_car && gone_car, "revisions: the made-up install's cars");
    if (behind_car && current_car && old_car && new_car && gone_car) {
      Inventory inv2 = inv;  // this release: three of them, and New York Circuit, raised to revision 2
      for (InventoryPort& p : inv2.ports) {
        p.rev = 1;  // the made-up revisions only, whatever the shipped inventory's ports are at
        if (p.media == behind_car->media || p.media == current_car->media || p.media == gone_car->media) p.rev = 2;
      }
      for (InventoryTrack& t : inv2.tracks) {
        if (t.key == "newyork" || t.key == "lemansbugatti") t.rev = 2;
      }
      for (const InventoryPort* p : {behind_car, current_car, old_car, gone_car}) install_pack(p->package, p->media);
      install_pack("4d53091054001007", "");  // New York Circuit (no record: 1, behind)
      install_pack("4d53091054001008", "");  // Le Mans Bugatti, recorded at 2: current
      RecordInstalled(PortsRecordPath(l), {{current_car->package, 2}, {"4d53091054001008", 2}}, &werr);
      ScanResult scan;
      FoundFile d1;
      d1.source_id = "fm3.disc1";
      d1.path = scratch / "fm3 disc 1.iso";
      scan.files = {d1};
      const ContentState s = ComputeState(inv2, l, scan);
      auto m = [](const InventoryPort* p) {
        std::string x = p->media;
        for (char& c : x) c = char(std::tolower(static_cast<unsigned char>(c)));
        return x;
      };
      const SourceState* fm3 = s.Find("fm3.disc1");
      const SourceState* ff = s.Find("fh2ff.disc");
      Check(s.behind_ports.count(m(behind_car)) && s.update_ports.count(m(behind_car)) && !s.behind_ports.count(m(current_car)) &&
                !s.behind_ports.count(m(old_car)) && !s.behind_ports.count(m(new_car)),
            "to update: installed with no record (revision 1) under a raised revision; recorded at it, or never raised: current");
      Check(fm3 && fm3->ports_update == 1 && fm3->ports_installed == 3 && fm3->light == Light::kFound && s.ports_update == 1,
            "to update: counted on its row (FM3 Disc 1, with cars still to install: Found)");
      Check(ff && ff->ports_installed == 1 && ff->ports_update == 0 && ff->ports_update_waiting == 1 &&
                ff->light == Light::kUpdateWaiting && s.behind_ports.count(m(gone_car)) && !s.update_ports.count(m(gone_car)) &&
                s.installed_port_media.count(m(gone_car)),
            "update waiting: its game not found, the car stays installed (and playable), the row grey, nothing offered");
      Check(s.behind_tracks == std::set<std::string>{"newyork"} && s.update_tracks == std::set<std::string>{"newyork"} &&
                fm3->tracks_update == 1 && s.tracks_update == 1,
            "tracks: New York Circuit with no record under revision 2 to update; Le Mans Bugatti recorded at 2 current");
      // Only what is new or behind is converted: the behind car and track, the new car; never the current ones, nor the
      // waiting one (its source is gone)
      const ConvertPlan plan = PlanConversion(inv2, s, {});
      auto has = [&](const InventoryPort* p) { return std::find(plan.cars.begin(), plan.cars.end(), p) != plan.cars.end(); };
      auto car_of = [&](const InventoryPort* p) {
        for (const InventoryPort& q : inv2.ports) {
          if (q.media == p->media) return &q;
        }
        return static_cast<const InventoryPort*>(nullptr);
      };
      Check(has(car_of(behind_car)) && has(car_of(new_car)) && !has(car_of(current_car)) && !has(car_of(old_car)) &&
                !has(car_of(gone_car)) && plan.update_cars == 1,
            "plan: the behind car again and the new car; not the current ones, not the waiting one (" +
                std::to_string(plan.update_cars) + " updates of " + std::to_string(plan.cars.size()) + ")");
      size_t installed_in_plan = 0;
      for (const InventoryPort* p : plan.cars) installed_in_plan += s.installed_port_media.count(m(p));
      Check(installed_in_plan == 1, "plan: of the installed cars only the one behind is converted again");
      bool ny = false, lm = false;
      for (const InventoryTrack* t : plan.tracks) ny |= t->key == "newyork", lm |= t->key == "lemansbugatti";
      Check(ny && !lm && plan.update_tracks == 1, "plan: New York Circuit again, Le Mans Bugatti (current) not");
      const ConvertPlan unticked = PlanConversion(inv2, s, {"fm3.disc1"});
      Check(std::find(unticked.cars.begin(), unticked.cars.end(), car_of(behind_car)) == unticked.cars.end() &&
                unticked.update_cars == 0 && unticked.update_tracks == 0,
            "plan: its row unticked, nothing updated");

      // What else a player or a mod puts in the content folder.
      Check(ForeignPackages(inv2, l).empty() && ForeignPacksNotice(ForeignPackages(inv2, l)).empty(),
            "store: FM4ever's own packages only, nothing foreign");
      // a copy of one of FM4ever's packages under another name of its form (after the package in directory order): the
      // state reads the package the inventory names, so the car recorded at its revision stays current
      install_pack("4d53091048fff999", current_car->media);
      const ContentState s2 = ComputeState(inv2, l, scan);
      std::string current_pkg = current_car->package;
      for (char& c : current_pkg) c = char(std::tolower(static_cast<unsigned char>(c)));
      Check(!s2.behind_ports.count(m(current_car)) && InstalledPorts(l, &inv2).at(m(current_car)).package == current_pkg,
            "store: a renamed copy of a car's package: the inventory's package is the car's, its recorded revision current");
      // (a folder is read in no fixed order on Linux: either package there; only the car's name is used without the inventory)
      const std::string loose = InstalledPorts(l).at(m(current_car)).package;
      Check(loose == "4d53091048fff999" || loose == current_pkg,
            "store: without the inventory, the car read from one of its two packages");
      // a third-party pack: a car folder, string and camera zips above the strings pack's, its header's display name;
      // FM4's own packs (Disc 2's) are never foreign; a leftover of a stopped install
      const std::string mod = "2A0B0C0D0E0F101112131415161718191A1B1C1D4D";
      install_pack(mod, "XXX_DriftMaster_99");
      {
        std::string hdr(8, '\0');
        for (char c : std::string("Drift Master")) hdr += '\0', hdr += c;
        hdr.resize(0x148, '\0');
        std::ofstream(ContentStore(l) / "Headers" / "00000002" / (mod + ".header"), std::ios::binary | std::ios::trunc) << hdr;
      }
      std::ofstream(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "StringTables_pri_30000.zip") << "z";
      std::ofstream(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "cameras_pri_30000.zip") << "z";
      install_pack("4d53091000000002", "");
      install_pack("4d53091048000777.fm4old", "");
      const std::vector<StorePackage> foreign = ForeignPackages(inv2, l);
      Check(foreign.size() == 3 && foreign[0].name == mod && foreign[0].display == "Drift Master" &&
                foreign[0].strings == std::vector<int>{30000} && foreign[0].cameras == std::vector<int>{30000} &&
                foreign[0].HidesNames() && foreign[0].HidesCameras() && foreign[1].name == "4d53091048000777.fm4old" &&
                foreign[1].leftover && foreign[2].name == "4d53091048fff999" &&
                foreign[2].copies_of == std::vector<std::string>{m(current_car)},
            "store: the third-party pack, the leftover and the renamed copy; not Disc 2's pack, not FM4ever's own");
      Check(!InstalledPorts(l, &inv2).count("xxx_driftmaster_99"), "store: a third-party pack's car is never a port");
      const std::string notice = ForeignPacksNotice(foreign);
      Check(notice == "A pack FM4ever didn't install, Drift Master (" + mod + "), carries its own car names and car picture "
                      "cameras that would hide FM4ever's: the game takes them from the highest-numbered pack only. While it's "
                      "there, ported cars and tracks show without names, and ported cars' pictures with the wrong camera. "
                      "Move it out of the 00000002 folder to fix this.",
            "store: the player's text names the pack, what won't show and what to do: " + notice);
      const std::vector<std::string> lines = ForeignPackageLogLines(foreign);
      Check(lines.size() == 3 && lines[0].find("StringTables_pri_30000.zip, cameras_pri_30000.zip") != std::string::npos &&
                lines[0].find("hides FM4ever's names and cameras") != std::string::npos &&
                lines[1].find("stopped part way") != std::string::npos && lines[2].find("a copy") != std::string::npos,
            "store: the log names each one and its zips");
      // below the strings pack's number (the Disc 3 mod's 25040): logged, never hides anything, no text for the player
      fs::rename(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "StringTables_pri_30000.zip",
                 ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "StringTables_pri_25040.zip", rec);
      fs::remove(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "cameras_pri_30000.zip", rec);
      const std::vector<StorePackage> low = ForeignPackages(inv2, l);
      Check(!low.empty() && low[0].strings == std::vector<int>{25040} && !low[0].HidesNames() && ForeignPacksNotice(low).empty(),
            "store: a string zip below the strings pack's: no text for the player");
      // only the camera zip at the strings pack's own number (a tie counts: which one the game takes isn't known)
      fs::remove(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "StringTables_pri_25040.zip", rec);
      std::ofstream(ContentStore(l) / "00000002" / mod / "Media" / "DLCZips" / "Cameras_PRI_25999.ZIP") << "z";
      Check(ForeignPacksNotice(ForeignPackages(inv2, l)) ==
                "A pack FM4ever didn't install, Drift Master (" + mod + "), carries its own car picture cameras that would "
                "hide FM4ever's: the game takes them from the highest-numbered pack only. While it's there, ported cars' "
                "pictures show with the wrong camera. Move it out of the 00000002 folder to fix this.",
            "store: a camera zip at the strings pack's number, any case");
      for (const char* p : {"4d53091048fff999", "4d53091000000002", "4d53091048000777.fm4old"}) {
        fs::remove_all(ContentStore(l) / "00000002" / p, rec);
        fs::remove(ContentStore(l) / "Headers" / "00000002" / (std::string(p) + ".header"), rec);
      }
      fs::remove_all(ContentStore(l) / "00000002" / mod, rec);
      fs::remove(ContentStore(l) / "Headers" / "00000002" / (mod + ".header"), rec);
      Check(IsFm4Package(inv2, "e3470a83732b9093d220bf7d6506fb30517900064d") && !IsFm4Package(inv2, mod) &&
                IsOwnPackageName("4D5309105400100A") && !IsOwnPackageName("4d53091048000777.fm4old"),
            "store: FM4's packages by the inventory's file names (any case), FM4ever's by their form");
      {
        std::ifstream hf(repo / "scripts" / "data" / "horizon_ports.json", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(hf)), std::istreambuf_iterator<char>());
        JsonValue reg;
        const JsonValue* sp = ParseJson(text, reg, nullptr) ? reg.Find("strings_pack") : nullptr;
        Check(sp && int(sp->Num("priority")) == kStringsPackPriority,
              "store: kStringsPackPriority is the strings pack's priority in horizon_ports.json");
      }
      // the record after the install: each car only once its install finished (hzbatch.py install's progress lines)
      InstallTracker ok_run, cut_run;
      for (const char* car : {"A_1", "B_2"}) {
        ConvertProgress p;
        p.step = "install";
        p.car = car;
        ok_run.OnProgress(p);
        cut_run.OnProgress(p);
      }
      ConvertProgress other;
      other.step = "built";
      other.car = "C_3";
      ok_run.OnProgress(other);
      Check(ok_run.Installed(true) == std::vector<std::string>{"A_1", "B_2"} && cut_run.Installed(false) == std::vector<std::string>{"A_1"},
            "record: a car counts once its install is done (the last one only when the install ended well)");
      const std::map<std::string, int> revs = CarRevisions(plan, {behind_car->media, "NOT_A_CAR_00"});
      Check(revs.size() == 1 && revs.count(behind_car->package) && revs.at(behind_car->package) == 2,
            "record: the behind car's package at its new revision");
      // A build that failed: the install skipped the car, nothing recorded, so it is still to update (its old pack, untouched,
      // still installed); one that went in is current
      RecordInstalled(PortsRecordPath(l), CarRevisions(plan, cut_run.Installed(false)), &werr);
      Check(ComputeState(inv2, l, scan).behind_ports.count(m(behind_car)) > 0,
            "record: a car that didn't go in stays to update, its installed pack untouched");
      RecordInstalled(PortsRecordPath(l), revs, &werr);
      RecordInstalled(PortsRecordPath(l), {{"4d53091054001007", 2}}, &werr);
      const ContentState after = ComputeState(inv2, l, scan);
      Check(after.behind_ports.count(m(behind_car)) == 0 && after.behind_tracks.empty() && after.behind_ports.count(m(gone_car)),
            "record: after the update the car and the track are current; the waiting car still behind");
      // the waiting car's game found again: it turns to update (yellow)
      FoundFile ffd;
      ffd.source_id = "fh2ff.disc";
      ffd.path = scratch / "fh2ff" / "default.xex";
      scan.files.push_back(ffd);
      const ContentState back = ComputeState(inv2, l, scan);
      const SourceState* ff2 = back.Find("fh2ff.disc");
      Check(ff2 && ff2->ports_update == 1 && ff2->ports_update_waiting == 0 && back.update_ports.count(m(gone_car)) &&
                ff2->light == Light::kFound,
            "update waiting: its game found again, the car is to update");
      // a row with nothing new, only updates: the yellow Update light
      Inventory one = inv2;
      std::erase_if(one.ports, [&](const InventoryPort& p) { return p.source == "fh2ff.disc" && p.media != gone_car->media; });
      const SourceState* ff3 = ComputeState(one, l, scan).Find("fh2ff.disc");
      Check(ff3 && ff3->light == Light::kUpdate, "lights: a row whose ports are all in, one with a newer version: Update");
      // a track whose sources are gone: waiting, still installed
      RecordInstalled(PortsRecordPath(l), {{"4d53091054001007", 1}}, &werr);
      const ContentState no_fm3 = ComputeState(inv2, l, ScanResult{});
      Check(no_fm3.behind_tracks.count("newyork") && no_fm3.update_tracks.empty() && no_fm3.tracks_update_waiting == 1 &&
                no_fm3.installed_tracks.count("newyork") && PlanConversion(inv2, no_fm3, {}).tracks.empty(),
            "tracks: FM3 not found: New York Circuit waits, stays installed, nothing offered");
    }
    fs::remove_all(l.paths.user, rec);
    fs::remove_all(lr.paths.user, rec);
  }

  // The engine sound of a car that gets its own (inventory "own_sound"), recorded beside its revision. One
  // installed by a setup that didn't record it (Linux before 0.7.2, whose decoder refused: its sound donor's sound) and
  // without its own banks is to update once; with its banks, or with a recorded sound, it is current.
  {
    const InventoryPort* own = nullptr;
    const InventoryPort* plain = nullptr;
    for (const InventoryPort& p : inv.ports) {
      if (p.own_sound && !own) own = &p;
      if (!p.own_sound && p.source == "fm3.disc1" && p.bank_needs.empty() && !plain) plain = &p;
    }
    Check(own && plain && own->game == "fm2023", "engine sound: the inventory's newer cars get their own sound, the others not");
    if (own && plain) {
      std::error_code rec;
      Layout l;
      l.paths.user = scratch / "sound-state";
      fs::remove_all(l.paths.user, rec);
      const fs::path pkg = ContentStore(l) / "00000002" / own->package;
      const fs::path loose = pkg / "Media" / "DLCZips" / "3103_pri_65";
      const fs::path lod1 = loose / "Media" / "audio" / "cars" / "Engines" / "Soundbanks" / "LOD1";
      fs::create_directories(loose / "Media" / "Cars" / own->media, rec);
      fs::create_directories(ContentStore(l) / "Headers" / "00000002", rec);
      std::ofstream(ContentStore(l) / "Headers" / "00000002" / (own->package + ".header")) << "h";
      WriteZip(pkg / "Media" / "DLCZips" / "3103_pri_65.zip", {{"media/cars/" + own->media + "/car.carbin", {1}, 0}}, false);
      std::ofstream(loose / "Media" / "Cars" / own->media / "Lamps.xml") << "<Lamps/>";
      std::string media = own->media;
      for (char& c : media) c = char(std::tolower(static_cast<unsigned char>(c)));
      auto behind = [&] { return ComputeState(inv, l, ScanResult{}).behind_ports.count(media) > 0; };
      const fs::path record = PortsRecordPath(l);
      std::string werr;
      Check(!HasOwnEngineBanks(pkg) && behind(), "engine sound: no record, no banks of its own (the donor's sound): to update");
      RecordInstalled(record, {{own->package, own->rev}}, &werr);
      Check(behind(), "engine sound: its revision recorded but not its sound (setup before 0.7.2): still to update");
      fs::create_directories(lod1, rec);
      std::ofstream(lod1 / "F23_Car_Exh.fsb") << "FSB5";
      Check(HasOwnEngineBanks(pkg) && !behind(), "engine sound: its own banks in the package (a Windows install): current");
      fs::remove_all(lod1, rec);
      // rebuilt and still the donor's (a fault a rebuild didn't mend): recorded, not offered again until its rev rises
      Check(RecordInstalled(record, {{own->package, own->rev}}, {{own->package, false}, {"4d530910480000aa", true}}, &werr) &&
                LoadPortsRecord(record).OwnSound(own->package) == 0 && LoadPortsRecord(record).OwnSound("4d530910480000aa") == -1 &&
                !behind(),
            "engine sound: recorded as the donor's: current; a sound named for a package not installed now is not recorded " + werr);
      Inventory raised = inv;
      for (InventoryPort& p : raised.ports) {
        if (p.media == own->media) ++p.rev;
      }
      Check(ComputeState(raised, l, ScanResult{}).behind_ports.count(media) > 0, "engine sound: the donor's, its revision raised: to update");
      RecordInstalled(record, {{own->package, own->rev}}, {{own->package, true}}, &werr);
      Check(LoadPortsRecord(record).OwnSound(own->package) == 1 && LoadPortsRecord(record).Rev(own->package) == own->rev && !behind(),
            "engine sound: recorded as its own: current");
      Check(ForgetInstalled(record, {own->package}, &werr) && LoadPortsRecord(record).OwnSound(own->package) == -1,
            "engine sound: a removed package's sound dropped");
      std::ofstream(record, std::ios::binary | std::ios::trunc)
          << R"({"packages": {"4d530910480004fa": 7}, "engine_sound": {"4d530910480004fa": "loud", "4d530910480004fb": "donor"}})";
      Check(LoadPortsRecord(record).OwnSound("4d530910480004fa") == -1 && LoadPortsRecord(record).OwnSound("4D530910480004FB") == 0,
            "engine sound: read case-blind; a value other than own / donor is no record");
      // the record of an install: the tracker's "built" lines, only the cars that get their own sound
      ConvertPlan plan;
      plan.cars = {own, plain};
      InstallTracker donor_run, own_run;
      ConvertProgress b;
      b.step = "built";
      b.status = "OK";
      b.car = own->media;
      own_run.OnProgress(b);
      b.what = "donor engine sound";
      donor_run.OnProgress(b);
      const std::vector<std::string> both = {own->media, plain->media};
      const std::map<std::string, bool> d = CarSounds(plan, both, donor_run), o = CarSounds(plan, both, own_run);
      Check(d.size() == 1 && d.count(own->package) && !d.at(own->package) && o.size() == 1 && o.at(own->package) &&
                CarSounds(plan, {plain->media}, donor_run).empty(),
            "engine sound: recorded from the built lines (donor engine sound or not), the cars without their own left out");
      fs::remove_all(l.paths.user, rec);
    }
  }

  // FM3's and Horizon's title update rows, their recognition and the found window's count.
  TitleUpdateRowTests(inv, scratch);
  UpdateLocationTests(inv, scratch);
  EuropeanUpdateTests(inv, scratch);
  ProgramFolderRecordTests(scratch);
  Fm4FilesTests(inv, scratch);
  // The October Car Pack and the LCE: Day1 DLC Pack, one row
  PackCopyRowTests(inv, scratch);

  // Forza Motorsport (2023)'s car packs (scripts\data\newer_cars.json "packs"): the game's folder found
  // by its markers and never walked, each pack a row made from it, all or nothing on the FM4 packs its cars read.
  {
    const InventorySource* steam = inv.Find("fm2023.steam");
    const InventorySource* pack = inv.Find("fm2023.pack.launch");
    const InventorySource* hpack = inv.Find("fm2023.pack.hypercar");
    std::vector<const InventoryPort*> cars, hcars;
    for (const InventoryPort& p : inv.ports) {
      if (p.source == "fm2023.pack.launch") cars.push_back(&p);
      if (p.source == "fm2023.pack.hypercar") hcars.push_back(&p);
    }
    // the second pack (Hypercar Royalty): every donor and sound donor on Disc 1, but the 918 Spyder is a Porsche, whose
    // make only the Porsche Expansion Pack adds: all seven need that pack and no other
    const bool hneeds_porsche = std::all_of(hcars.begin(), hcars.end(), [](const InventoryPort* p) {
      std::set<std::string> packs;
      for (const BankNeed& n : p->bank_needs) packs.insert(n.any_of.begin(), n.any_of.end());
      return packs == std::set<std::string>{"fm4.pack.34"} && p->source_files.size() == 1 && p->game == "fm2023" &&
             p->package.rfind("4d53091048", 0) == 0 && p->own_sound;
    });
    const bool needs_all = std::all_of(cars.begin(), cars.end(), [](const InventoryPort* p) {
      std::set<std::string> packs;
      for (const BankNeed& n : p->bank_needs) packs.insert(n.any_of.begin(), n.any_of.end());
      return packs == std::set<std::string>{"fm4.pack.25", "fm4.pack.29", "fm4.pack.34"} && p->source_files.size() == 1 &&
             p->game == "fm2023" && p->package.rfind("4d53091048", 0) == 0;
    });
    // only cars of a pack: one of no pack (an unreleased car, never in the inventory) is absent
    const bool only_packed = std::all_of(inv.ports.begin(), inv.ports.end(), [&inv](const InventoryPort& p) {
      if (p.game != "fm2023") return true;
      const InventorySource* s = inv.Find(p.source);
      return s && s->made_from == "fm2023.steam" && p.source.rfind("fm2023.pack.", 0) == 0;
    });
    Check(steam && pack && steam->form == "marker" && steam->markers.size() == 2 && !IsPortSourceRow(*steam) &&
              IsPortSourceRow(*pack) && pack->made_from == "fm2023.steam" && pack->display_name == "Mid-engine Madness Launch Pack" &&
              pack->ports == 7 && pack->size > 0 && cars.size() == 7 && needs_all && only_packed &&
              std::string(GameName("fm2023")) == "Forza Motorsport (2023)" && std::string(GameDiscSource("fm2023")) == "fm2023.steam",
          "fm2023: the game's folder (markers), the launch pack's row with its 7 cars, each needing the 3 FM4 packs any of "
          "them reads; no car of no pack in the inventory");
    Check(hpack && IsPortSourceRow(*hpack) && hpack->made_from == "fm2023.steam" &&
              hpack->display_name == "Hypercar Royalty Car Pack" && hpack->ports == 7 && hpack->size > 0 && hcars.size() == 7 &&
              hneeds_porsche && hcars.front()->media == "POR_918Spyder_14" && hcars.back()->media == "AST_Valkyrie_23",
          "fm2023: the Hypercar Royalty pack's row with its 7 cars in shop order, each needing the Porsche Expansion Pack only");
    // A made-up install folder: the markers, both packs' car zips, and many files deeper in (never looked at)
    const fs::path game = scratch / "fm2023" / "steamapps" / "common" / "Forza Motorsport";
    std::error_code ec;
    fs::remove_all(scratch / "fm2023", ec);
    if (steam) {
      for (const std::string& m : steam->markers) {
        fs::create_directories((game / PathFromUtf8(m)).parent_path(), ec);
        std::ofstream(game / PathFromUtf8(m), std::ios::binary) << "x";
      }
    }
    for (const InventoryPort* p : cars) std::ofstream(game / PathFromUtf8(p->source_files[0]), std::ios::binary) << "z";
    for (const InventoryPort* p : hcars) std::ofstream(game / PathFromUtf8(p->source_files[0]), std::ios::binary) << "z";
    fs::create_directories(game / "media" / "pcfamily" / "audio", ec);
    for (int i = 0; i < 40; ++i) std::ofstream(game / "media" / "pcfamily" / "audio" / ("bank" + std::to_string(i) + ".bank")) << "b";
    std::ofstream(scratch / "fm2023" / "steamapps" / "other.txt") << "o";
    auto scan_of = [&](const fs::path& root) {
      ScanResult r;
      ScanPaths({root}, inv, r, nullptr, {});
      return r;
    };
    const ScanResult lib = scan_of(scratch / "fm2023");  // Steam's library folder: the install inside it
    const FoundFile* g1 = lib.ForSource("fm2023.steam");
    Check(g1 && g1->path.filename() == "Forza Motorsport" && g1->kind == FoundKind::kDiscImage && lib.files_seen == 2,
          "fm2023: found inside the folder added, by its markers, and not walked (" + std::to_string(lib.files_seen) + " seen)");
    const ScanResult s2 = scan_of(game), s3 = scan_of(game / "media"), s4 = scan_of(game / "media" / "pcfamily");
    const FoundFile* g2 = s2.ForSource("fm2023.steam");
    const FoundFile* g3 = s3.ForSource("fm2023.steam");
    const FoundFile* g4 = s4.ForSource("fm2023.steam");
    Check(g2 && g3 && g4 && g2->path.filename() == "Forza Motorsport" && g3->path == g2->path && g4->path == g2->path,
          "fm2023: the install folder added itself, or its media\\ or media\\pcfamily\\: the install folder");
    const fs::path game_found = g2 ? g2->path : fs::path();
    Check(!scan_of(game / "media" / "pcfamily" / "audio").ForSource("fm2023.steam"),
          "fm2023: a folder off the markers' way is not the install");
    // The lights and the plan, on a made-up content store: FM4's three packs installed or not
    Layout l;
    l.paths.user = scratch / "fm2023-state";
    fs::remove_all(l.paths.user, ec);
    auto install_fm4 = [&](const std::string& id) {
      const InventorySource* s = inv.Find(id);
      if (!s) return;
      fs::create_directories(ContentStore(l) / "00000002" / s->file_name, ec);
      fs::create_directories(ContentStore(l) / "Headers" / "00000002", ec);
      std::ofstream(ContentStore(l) / "Headers" / "00000002" / (s->file_name + ".header")) << "h";
    };
    install_fm4("fm4.pack.34");
    install_fm4("fm4.pack.29");
    ScanResult found = scan_of(game);
    const ContentState wait = ComputeState(inv, l, found);
    // how many of a plan's cars come from each pack
    auto planned_from = [](const ConvertPlan& p, const char* source) {
      return static_cast<size_t>(std::count_if(p.cars.begin(), p.cars.end(), [source](const InventoryPort* c) {
        return c->source == source;
      }));
    };
    const SourceState* row = wait.Find("fm2023.pack.launch");
    const SourceState* hrow = wait.Find("fm2023.pack.hypercar");
    const ConvertPlan wait_plan = PlanConversion(inv, wait, {});
    Check(row && !game_found.empty() && row->found == game_found && row->light == Light::kFound && row->ports_waiting == 7 &&
              row->waiting_for == "November Speed Pack" && planned_from(wait_plan, "fm2023.pack.launch") == 0,
          "fm2023: one FM4 pack missing (November Speed Pack): all seven of the launch pack wait");
    Check(hrow && hrow->found == game_found && hrow->light == Light::kFound && hrow->ports_waiting == 0 &&
              planned_from(wait_plan, "fm2023.pack.hypercar") == 7 && wait_plan.cars.size() == 7 &&
              PlanConversion(inv, wait, {"fm2023.pack.hypercar"}).cars.empty(),
          "fm2023: the Hypercar Royalty pack needs only the Porsche Expansion Pack, which is in: its seven are converted, "
          "unticked nothing");
    install_fm4("fm4.pack.25");
    const ContentState ready = ComputeState(inv, l, found);
    row = ready.Find("fm2023.pack.launch");
    hrow = ready.Find("fm2023.pack.hypercar");
    const ConvertPlan plan = PlanConversion(inv, ready, {});
    const size_t planned = planned_from(plan, "fm2023.pack.launch");
    Check(row && row->light == Light::kFound && row->ports_waiting == 0 && row->ports_default == 7 && planned == 7 &&
              hrow && hrow->light == Light::kFound && hrow->ports_default == 7 &&
              planned_from(plan, "fm2023.pack.hypercar") == 7 && plan.games.count("fm2023") && plan.cars.size() == 14,
          "fm2023: the game's folder and the three FM4 packs: both packs' fourteen are converted, nothing else");
    Check(plan.install_bytes == pack->size / 7 * 7 + (hpack ? hpack->size / 7 * 7 : 0),
          "fm2023: the install's size is the packs' own, not the per-car estimate");
    const ConvertPlan launch_only = PlanConversion(inv, ready, {"fm2023.pack.hypercar"});
    Check(PlanConversion(inv, ready, {"fm2023.pack.launch", "fm2023.pack.hypercar"}).cars.empty() &&
              launch_only.cars.size() == 7 && planned_from(launch_only, "fm2023.pack.launch") == 7 &&
              launch_only.install_bytes == pack->size / 7 * 7,
          "fm2023: both packs unticked: nothing; one unticked: the other's seven");
    const ContentState none = ComputeState(inv, l, ScanResult{});
    row = none.Find("fm2023.pack.launch");
    hrow = none.Find("fm2023.pack.hypercar");
    Check(row && row->found.empty() && row->light == Light::kNotProvided && row->ports_waiting == 7 && hrow &&
              hrow->found.empty() && hrow->light == Light::kNotProvided && PlanConversion(inv, none, {}).cars.empty(),
          "fm2023: the game's folder not added: not provided, nothing converted");
    if (!cars.empty()) fs::remove(game / PathFromUtf8(cars.back()->source_files[0]), ec);
    const ContentState partial = ComputeState(inv, l, found);
    row = partial.Find("fm2023.pack.launch");
    hrow = partial.Find("fm2023.pack.hypercar");
    const ConvertPlan partial_plan = PlanConversion(inv, partial, {});
    Check(row && row->found.empty() && !row->problem.empty() && planned_from(partial_plan, "fm2023.pack.launch") == 0 &&
              hrow && hrow->found == game_found && planned_from(partial_plan, "fm2023.pack.hypercar") == 7 &&
              partial_plan.cars.size() == 7,
          "fm2023: a copy of the folder without one car's file: that pack is not offered, the other is (" +
              (row ? row->problem : "") + ")");
    // ConvertSourcesJson names the game's folder for the converter (setup passes it as --fm2023 as well)
    const std::string sj = ConvertSourcesJson(inv, ready, l, plan);
    Check(sj.find("\"fm2023.steam\"") != std::string::npos, "fm2023: the game's folder in the converter's sources.json");
    fs::remove_all(l.paths.user, ec);
    fs::remove_all(scratch / "fm2023", ec);
  }

  // The converter's manifest (scripts\data\convert_manifest.json, convert_sources.py): only files the
  // converters read are staged and checked, so no program file (a tester's Redump Horizon disc,
  // stopped on SpeechFacade_default.xex); each entry is [path, size, SHA-1] with an optional
  // list of accepted other versions [size, SHA-1, note].
  {
    std::ifstream mf(repo / "scripts" / "data" / "convert_manifest.json", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    JsonValue m;
    const bool parsed = !text.empty() && ParseJson(text, m, &err) && m.Find("trees") && m.Find("trees")->IsArray();
    Check(parsed, "convert manifest: parses " + err);
    size_t files = 0, xex = 0, malformed = 0;
    auto sha_ok = [](const JsonValue& v) {
      return v.IsString() && v.string.size() == 40 &&
             std::all_of(v.string.begin(), v.string.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
    };
    for (const JsonValue& t : parsed ? m.Find("trees")->array : std::vector<JsonValue>{}) {
      for (const JsonValue& f : t.Find("files") ? t.Find("files")->array : std::vector<JsonValue>{}) {
        ++files;
        const bool shape = f.IsArray() && (f.array.size() == 3 || f.array.size() == 4) && f.array[0].IsString() &&
                           f.array[1].IsNumber() && sha_ok(f.array[2]) &&
                           (f.array.size() == 3 || (f.array[3].IsArray() &&
                                                    std::all_of(f.array[3].array.begin(), f.array[3].array.end(),
                                                                [&](const JsonValue& a) {
                                                                  return a.IsArray() && a.array.size() >= 2 &&
                                                                         a.array[0].IsNumber() && sha_ok(a.array[1]);
                                                                })));
        malformed += shape ? 0 : 1;
        if (shape) {
          const std::string p = LowerAscii(f.array[0].string);
          xex += p.size() >= 4 && p.compare(p.size() - 4, 4, ".xex") == 0;
        }
      }
    }
    Check(parsed && files > 0 && malformed == 0 && xex == 0,
          "convert manifest: " + std::to_string(files) + " files, " + std::to_string(malformed) + " malformed, " +
              std::to_string(xex) + " program files");
    // A tree's "renamed" {path: [other name, ...]}: each path one of its files. The FM3 Ultimate
    // Collection Disc 2's editions of the four Disc 2 packs hold the database patch as <n>005
    // for <n>000: without the rename those packs' cars were never converted from that disc.
    size_t bad_renames = 0;
    std::set<std::string> renamed_patches;
    for (const JsonValue& t : parsed ? m.Find("trees")->array : std::vector<JsonValue>{}) {
      const JsonValue* r = t.Find("renamed");
      if (!r) continue;
      std::set<std::string> paths;
      for (const JsonValue& f : t.Find("files") ? t.Find("files")->array : std::vector<JsonValue>{}) {
        if (f.IsArray() && !f.array.empty() && f.array[0].IsString()) paths.insert(f.array[0].string);
      }
      if (!r->IsObject()) {
        ++bad_renames;
        continue;
      }
      for (const auto& [path, others] : r->object) {
        const bool ok = paths.count(path) && others.IsArray() && !others.array.empty() &&
                        std::all_of(others.array.begin(), others.array.end(), [](const JsonValue& o) { return o.IsString(); });
        bad_renames += ok ? 0 : 1;
        if (ok && t.Find("tree") && t.Find("tree")->IsString()) {
          renamed_patches.insert(t.Find("tree")->string + ":" + LowerAscii(path) + ">" + LowerAscii(others.array[0].string));
        }
      }
    }
    const std::set<std::string> want_patches = {
        "fm3/packs/AsianCarPack:media/db/patch/19000_execute.sql>media/db/patch/19005_execute.sql",
        "fm3/packs/EuropeanCarPack:media/db/patch/20000_execute.sql>media/db/patch/20005_execute.sql",
        "fm3/packs/AmericanCarPack:media/db/patch/21000_execute.sql>media/db/patch/21005_execute.sql",
        "fm3/packs/RoadRacingTrackPack:media/db/patch/96000_execute.sql>media/db/patch/96005_execute.sql"};
    Check(parsed && bad_renames == 0 &&
              std::includes(renamed_patches.begin(), renamed_patches.end(), want_patches.begin(), want_patches.end()),
          "convert manifest: other editions' names (" + std::to_string(renamed_patches.size()) + " renames, " +
              std::to_string(bad_renames) + " malformed; the FM3 Ultimate Collection's four Disc 2 patches)");
    // FM3's Ultimate Collection Disc 1: every fm3/disc1 file it holds in another version is an accepted other
    // version in the manifest (cars' and tracks' entries), and disc_editions.json knows each of those by its size and
    // SHA-1; its database and the zips with entries the original lacks have a recipe that makes them read like the
    // original's.
    {
      JsonValue ed;
      std::ifstream ef(repo / "scripts" / "data" / "disc_editions.json", std::ios::binary);
      const std::string es((std::istreambuf_iterator<char>(ef)), std::istreambuf_iterator<char>());
      const bool ed_parsed = ParseJson(es, ed, nullptr) && ed.IsObject();
      const JsonValue* uc = ed_parsed && ed.Find("editions") ? ed.Find("editions")->Find("fm3.disc1.uc") : nullptr;
      const JsonValue* uc_files = uc ? uc->Find("files") : nullptr;
      size_t alt_entries = 0, unknown = 0, recipes = 0;
      std::set<std::string> alt_paths;
      for (const char* key : {"trees", "track_trees"}) {
        for (const JsonValue& t : parsed && m.Find(key) ? m.Find(key)->array : std::vector<JsonValue>{}) {
          if (t.Str("tree") != "fm3/disc1") continue;
          for (const JsonValue& f : t.Find("files") ? t.Find("files")->array : std::vector<JsonValue>{}) {
            if (!f.IsArray() || f.array.size() < 4) continue;
            for (const JsonValue& a : f.array[3].array) {
              if (!a.IsArray() || a.array.size() < 3 || a.array[2].string.find("fm3.disc1.uc") == std::string::npos) continue;
              ++alt_entries;
              const std::string p = LowerAscii(f.array[0].string);
              alt_paths.insert(p);
              const JsonValue* r = uc_files ? uc_files->Find(p) : nullptr;
              unknown += !(r && uint64_t(r->Num("size")) == uint64_t(a.array[0].number) && r->Str("sha1") == a.array[1].string);
            }
          }
        }
      }
      for (const auto& [p, r] : uc_files && uc_files->IsObject() ? uc_files->object
                                                                  : std::vector<std::pair<std::string, JsonValue>>{}) {
        recipes += r.Find("db") || r.Find("zip");
      }
      const JsonValue* gamedb = uc_files ? uc_files->Find("media/db/gamedb.slt") : nullptr;
      Check(uc_files && alt_paths.size() == uc_files->object.size() && alt_entries >= alt_paths.size() && unknown == 0 &&
                gamedb && gamedb->Find("db") && recipes >= 4,
            "convert manifest: FM3's Ultimate Collection Disc 1 (" + std::to_string(alt_paths.size()) + " files in another "
                "version, " + std::to_string(unknown) + " without their recipe entry, " + std::to_string(recipes) +
                " made to read like the original's)");
    }
    // The ported tracks' files: per track the donor files its build reads, the same shape;
    // the Ultimate Collection's Road Racing Track Pack carries FM3 title update 4's three Rally di Positano
    // camera files (accepted other versions); the art that ships never holds FM3's own textures
    // (originals\_0x*.png: made on the player's PC).
    std::set<std::string> track_keys;
    size_t track_files = 0, track_malformed = 0, cam_alts = 0, fm3_textures = 0, art_files = 0;
    size_t editions = 0, patched = 0, made = 0, fm3_derived = 0;
    const JsonValue* tt = parsed ? m.Find("track_trees") : nullptr;
    for (const JsonValue& t : tt && tt->IsArray() ? tt->array : std::vector<JsonValue>{}) {
      const bool head = t.Find("tree") && t.Find("kind") && t.Find("sources") && t.Find("track") && t.Find("files");
      track_malformed += head ? 0 : 1;
      if (!head) continue;
      track_keys.insert(t.Str("track"));
      // Sidewinder's files out of the Forza Ultimate Track Pack, staged when Motorsport Legends isn't there
      editions += t.Str("tree") == "fm3/packs/UltimateTrackPack" && t.Str("instead_of") == "fm3/packs/MotorsportLegends";
      for (const JsonValue& f : t.Find("files")->array) {
        ++track_files;
        const bool shape = f.IsArray() && (f.array.size() == 3 || f.array.size() == 4) && f.array[0].IsString() &&
                           f.array[1].IsNumber() && sha_ok(f.array[2]);
        track_malformed += shape ? 0 : 1;
        if (shape && f.array.size() == 4 && t.Str("tree") == "fm3/packs/RoadRacingTrackPack" &&
            LowerAscii(f.array[0].string).find("cams.xml") != std::string::npos) {
          ++cam_alts;
        }
      }
    }
    const JsonValue* ta = parsed ? m.Find("track_art") : nullptr;
    for (const auto& [track, art] :
         ta && ta->IsObject() ? ta->object : std::vector<std::pair<std::string, JsonValue>>{}) {
      for (const JsonValue& f : art.Find("files") ? art.Find("files")->array : std::vector<JsonValue>{}) {
        ++art_files;
        const std::string p = LowerAscii(f.string);
        fm3_textures += p.rfind("originals/_0x", 0) == 0;
        // drawn over FM3's art: a repaint or a logo never ships as an image
        fm3_derived += p.rfind("replacements/_0x", 0) == 0 || p.find("/track_logos") != std::string::npos;
      }
      patched += art.Find("patched") ? art.Find("patched")->array.size() : 0;
      made += art.Find("made") ? art.Find("made")->array.size() : 0;
    }
    Check(track_keys == std::set<std::string>{"newyork", "lemansbugatti", "positano", "sidewinder", "crownjewel", "tokyo", "strings"} &&
              track_files > 0 && track_malformed == 0 && cam_alts == 3 && art_files > 0 && fm3_textures == 0 &&
              fm3_derived == 0 && patched == 11 && made == 6 && editions == 6,
          "convert manifest: the tracks' files (" + std::to_string(track_files) + " files, " +
              std::to_string(track_malformed) + " malformed, " + std::to_string(cam_alts) +
              " Positano camera files with the Ultimate Collection's version, " + std::to_string(art_files) +
              " art files as they are, " + std::to_string(fm3_textures) + " of FM3's own textures, " +
              std::to_string(fm3_derived) + " drawn over FM3's art, " + std::to_string(patched) +
              " repaints as patches, " + std::to_string(made) + " logos made by the build, " +
              std::to_string(editions) + " Forza Ultimate Track Pack trees)");
  }

  // A real downloaded pack: header facts, matching, block check.
  const fs::path hyundai = repo / "data" / "dlc" / "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
  std::error_code ec;
  if (fs::exists(hyundai, ec)) {
    PackageInfo info;
    const bool read = ReadPackageInfo(hyundai, info);
    Check(read && info.title_id == kTitleFm4 && info.content_type == kContentTypeMarketplace &&
              info.license_mask == 1,
          "package info: " + info.display_name);
    const InventorySource* s = MatchPackage(inv, info, hyundai, fs::file_size(hyundai));
    Check(s && s->id == "fm4.pack.28", "matches fm4.pack.28");
    StfsPackage pkg;
    uint64_t bad = 99;
    const bool verified = pkg.Open(hyundai, &err) && pkg.Verify({}, &bad, &err);
    Check(verified && bad == 0, "verify: " + std::to_string(pkg.entries().size()) + " entries, " +
                                    std::to_string(pkg.FileBytes()) + " bytes, bad blocks " +
                                    std::to_string(bad));
  } else {
    std::printf("skip  data\\dlc not here\n");
  }

  // Install into a scratch content root and compare with what FM4ever.exe installed itself.
  const fs::path test_user = repo / "data" / "user-test";
  const fs::path disc2 = repo / "data" / "extracted" / "disc2" / "content" / "0000000000000000" /
                         "4d530910" / "00000002" / "4d53091000000004";
  if (fs::exists(hyundai, ec) && fs::exists(test_user, ec)) {
    Layout layout;
    layout.paths.user = scratch / "user";
    fs::remove_all(layout.paths.user, ec);
    const fs::path game_store = test_user / "0000000000000000" / "4D530910";
    const fs::path our_store = ContentStore(layout);
    std::vector<InstallItem> items(1);
    items[0].source_id = "fm4.pack.28";
    items[0].display_name = "Hyundai Veloster Bonus Pack";
    items[0].package = hyundai;
    items[0].install_name = "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
    if (fs::exists(disc2, ec)) {
      InstallItem d;
      d.source_id = "fm4.pack.4";
      d.display_name = "Autovista Car Pack";
      d.package = disc2;
      d.install_name = "4d53091000000004";
      items.push_back(d);
    }
    const bool prepared = PrepareInstall(items, &err);
    Check(prepared, "prepare " + err);
    std::atomic<bool> cancel{false};
    size_t calls = 0;
    InstallOutcome out = InstallPackages(items, layout, cancel, [&](const InstallProgress&) { ++calls; });
    Check(out.status == InstallStatus::kDone && out.installed == items.size(),
          "install " + std::to_string(out.installed) + " packages " + out.error + " (" +
              std::to_string(calls) + " progress calls)");
    for (const InstallItem& item : items) {
      std::string why;
      const bool same_tree =
          SameTree(our_store / "00000002" / item.install_name, game_store / "00000002" / item.install_name, &why);
      Check(same_tree, item.display_name + ": files as the game installed them, " + why);
      // The SDK leaves two fields uninitialised (0x132-0x137, 0x144-0x147); compare the rest.
      std::vector<uint8_t> a = ReadAll(our_store / "Headers" / "00000002" / (item.install_name + ".header"));
      std::vector<uint8_t> b = ReadAll(game_store / "Headers" / "00000002" / (item.install_name + ".header"));
      bool same = a.size() == b.size();
      for (size_t i = 0; same && i < a.size(); ++i) {
        if ((i >= 0x132 && i < 0x138) || (i >= 0x144 && i < 0x148)) continue;
        same = a[i] == b[i];
      }
      Check(same, item.display_name + ": header as the game wrote it (" + std::to_string(a.size()) + " bytes)");
      Check(fs::exists(layout.paths.user / "fm4_installed" / item.install_name, ec), item.display_name + ": marker");
      Check(IsPackageInstalled(layout, item.install_name), item.display_name + ": installed light");
    }
    Check(!fs::exists(layout.paths.user / "fm4_setup_staging", ec), "no staging left");
    // Cancel before the first package: nothing installed.
    std::atomic<bool> cancelled{true};
    InstallOutcome c = InstallPackages(items, layout, cancelled, {});
    Check(c.status == InstallStatus::kCancelled && c.installed == 0, "cancel between packages");
    fs::remove_all(layout.paths.user, ec);
  }

  // A deep user folder: the pack's files go past MAX_PATH, and install anyway.
  if (fs::exists(hyundai, ec)) {
    Layout layout;
    layout.paths.user = scratch / ("deep-user-" + std::string(std::max<int>(0, 130 - int(PathToUtf8(scratch).size())), 'x'));
    const fs::path io = LongPath(layout.paths.user);
    fs::remove_all(io, ec);
    std::vector<InstallItem> items(1);
    items[0].source_id = "fm4.pack.28";
    items[0].display_name = "Hyundai Veloster Bonus Pack";
    items[0].package = hyundai;
    items[0].install_name = "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
    std::atomic<bool> cancel{false};
    InstallOutcome out = InstallPackages(items, layout, cancel, {});
    size_t deepest = 0, files = 0;
    for (fs::recursive_directory_iterator it(io, ec), end; !ec && it != end; it.increment(ec)) {
      if (!it->is_regular_file()) continue;
      ++files;
      deepest = std::max(deepest, DisplayPath(it->path()).size());
    }
    Check(out.status == InstallStatus::kDone && out.installed == 1 && IsPackageInstalled(layout, items[0].install_name) &&
              deepest > 260,
          "deep user folder (" + std::to_string(PathToUtf8(layout.paths.user).size()) + " characters): installed " +
              std::to_string(files) + " files, deepest path " + std::to_string(deepest) + " characters " + out.error);
    const std::pair<uint64_t, uint64_t> size = TreeSize(layout.paths.user);
    Check(size.second == files, "deep user folder: uninstall's size counts every file (" + std::to_string(size.second) + ")");
    fs::remove_all(io, ec);
    Check(!fs::exists(io, ec), "deep user folder removed");
  }

  // Packs as unpacked folders, in Xenia's layout (<content>\4D530910\00000002\<name>\ beside
  // Headers\00000002\<name>.header): found, checked file by file, installed byte for byte as the package.
  if (fs::exists(hyundai, ec)) {
    const std::string name = "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
    const fs::path set = scratch / "xenia" / "content" / "4D530910";
    fs::remove_all(scratch / "xenia", ec);
    StfsPackage pkg;
    const bool unpacked = pkg.Open(hyundai, &err) && pkg.Extract(set / "00000002" / name, {}, &err);
    Check(unpacked, "unpacked the Hyundai pack " + err);
    // A Xenia header beside it; and an Xenia-only extra file (harmless, left out).
    const std::vector<uint8_t> hdr = MakeContentHeader(pkg.info(), name, kTitleFm4);
    fs::create_directories(set / "Headers" / "00000002", ec);
    std::ofstream(set / "Headers" / "00000002" / (name + ".header"), std::ios::binary)
        .write(reinterpret_cast<const char*>(hdr.data()), std::streamsize(hdr.size()));
    std::ofstream(set / "00000002" / name / "desktop.ini") << "[.ShellClassInfo]\n";
    ScanResult scan;
    ScanPaths({scratch / "xenia"}, inv, scan, nullptr, {});
    const FoundFile* f = scan.ForSource("fm4.pack.28");
    Check(f && f->unpacked && f->problem.empty() && fs::equivalent(f->path, set / "00000002" / name, ec),
          "unpacked folder: found as fm4.pack.28");
    // Its inventory facts make the very header the package does.
    const InventorySource* src = inv.Find("fm4.pack.28");
    Check(src && src->has_header && src->files.size() == 11 &&
              MakeContentHeader(PackInfoOf(*src), name, kTitleFm4) == hdr,
          "unpacked folder: the inventory's header facts are the package's");
    // Installed from the folder (a scratch content root) and from the package (another): the same.
    Layout la, lb;
    la.paths.user = scratch / "user-folder";
    lb.paths.user = scratch / "user-package";
    for (const Layout* l : {&la, &lb}) fs::remove_all(l->paths.user, ec);
    ContentState st = ComputeState(inv, la, scan);
    std::vector<InstallItem> items;
    for (InstallItem& it : PlanInstall(st)) {
      if (it.source_id == "fm4.pack.28") items.push_back(it);
    }
    std::atomic<bool> no{false};
    const bool prepared = items.size() == 1 && PrepareInstall(items, &err);
    InstallOutcome oa = prepared ? InstallPackages(items, la, no, {}) : InstallOutcome{};
    InstallItem from_pkg = items.empty() ? InstallItem{} : items[0];
    from_pkg.package = hyundai;
    std::vector<InstallItem> pitems{from_pkg};
    PrepareInstall(pitems, &err);
    InstallOutcome ob = InstallPackages(pitems, lb, no, {});
    std::string why;
    const fs::path sa = ContentStore(la), sb = ContentStore(lb);
    Check(prepared && oa.status == InstallStatus::kDone && ob.status == InstallStatus::kDone &&
              SameTree(sa / "00000002" / name, sb / "00000002" / name, &why) &&
              ReadAll(sa / "Headers" / "00000002" / (name + ".header")) ==
                  ReadAll(sb / "Headers" / "00000002" / (name + ".header")) &&
              fs::exists(la.paths.user / "fm4_installed" / name, ec) && IsPackageInstalled(la, name) &&
              !fs::exists(sa / "00000002" / name / "desktop.ini", ec),
          "unpacked folder: installed byte for byte as the package (the extra file left out) " + oa.error + why);
    // Renamed: known by the Xenia header beside it, else by its Media\<offer>.puboffer.
    fs::rename(set / "00000002" / name, set / "00000002" / "renamed", ec);
    fs::rename(set / "Headers" / "00000002" / (name + ".header"), set / "Headers" / "00000002" / "renamed.header", ec);
    const InventorySource* by_header = MatchPackFolder(inv, set / "00000002" / "renamed");
    fs::remove(set / "Headers" / "00000002" / "renamed.header", ec);
    const InventorySource* by_offer = MatchPackFolder(inv, set / "00000002" / "renamed");
    Check(by_header && by_header->id == "fm4.pack.28" && by_offer && by_offer->id == "fm4.pack.28",
          "unpacked folder: a renamed one known by its header, then by its offer");
    // A file missing and one changed: found but not used, and which files is said.
    const fs::path dir = set / "00000002" / "renamed";
    std::vector<std::string> rels;
    for (const PackFile& pf : src->files) rels.push_back(pf.path);
    fs::remove(dir / PathFromUtf8(rels[0]), ec);
    {
      std::fstream g(dir / PathFromUtf8(rels[1]), std::ios::binary | std::ios::in | std::ios::out);
      g.seekp(0);
      g.put('X');
    }
    ScanResult bad;
    ScanPaths({scratch / "xenia"}, inv, bad, nullptr, {});
    PackFolderCheck quick = QuickCheckPackFolder(*src, dir);
    PackFolderCheck full_check;
    InstallItem bi = items.empty() ? InstallItem{} : items[0];
    bi.package = dir;
    const bool refused = !InstallPackFolder(bi, la, {}, &full_check, &err);
    Check(!bad.ForSource("fm4.pack.28") && quick.missing.size() == 1 && quick.different.empty() && refused &&
              full_check.missing.size() == 1,
          "unpacked folder: a missing file is caught when scanning (" + quick.Summary() + ")");
    fs::copy_file(sb / "00000002" / name / PathFromUtf8(rels[0]).make_preferred(), dir / PathFromUtf8(rels[0]), ec);
    PackFolderCheck changed;
    const bool refused2 = !InstallPackFolder(bi, la, {}, &changed, &err);
    Check(refused2 && changed.different.size() == 1 && changed.different[0] == rels[1] &&
              changed.Details().find(PathToUtf8(PathFromUtf8(rels[1]).make_preferred())) != std::string::npos,
          "unpacked folder: a changed file is caught by its SHA-1 when installing (" + changed.Summary() + ")");
    for (const fs::path& p : {scratch / "xenia", la.paths.user, lb.paths.user}) fs::remove_all(p, ec);
  }

  // Which file a source is installed from, and the image check on the
  // install path (an older, different Disc 1 image remembered from Downloads
  // was installed instead of the one just picked, and refused by its SHA-1).
  {
    ScanResult two;
    FoundFile older, newer;
    older.path = scratch / "Downloads" / "Play Disc.iso";
    newer.path = scratch / "Game Files" / "DVD1.iso";
    older.kind = newer.kind = FoundKind::kDiscImage;
    older.source_id = newer.source_id = "fm4.disc1";
    two.files = {older, newer};
    const bool newest = two.ForSource("fm4.disc1") && two.ForSource("fm4.disc1")->path == newer.path;
    two.Reject(newer.path, "", "fm4.disc1", "DVD1.iso isn't the version FM4ever needs");
    const bool next = two.ForSource("fm4.disc1") && two.ForSource("fm4.disc1")->path == older.path;
    two.Reject(older.path, "", "fm4.disc1", "Play Disc.iso isn't the version FM4ever needs");
    ContentState st = ComputeState(inv, Layout{}, two);
    const SourceState* d1 = st.Find("fm4.disc1");
    Check(newest && next && !two.ForSource("fm4.disc1") && d1 && d1->light == Light::kNotFound && !d1->problem.empty(),
          "the file added last is the one installed; a refused one gives way to the next, then the row says why");
    // Two copies of the title update, the one found last damaged (one byte): the install takes the
    // damaged one, refuses it by its SHA-1, names it, and goes on with the good one.
    const fs::path good_tu = repo / "Game Files" / "tu00000008_00000000";
    if (fs::exists(good_tu, ec)) {
      const fs::path bad_tu = scratch / "another copy" / "tu00000008_00000000";
      fs::create_directories(bad_tu.parent_path(), ec);
      fs::copy_file(good_tu, bad_tu, fs::copy_options::overwrite_existing, ec);
      {
        std::fstream g(bad_tu, std::ios::binary | std::ios::in | std::ios::out);
        g.seekg(0x200000);
        const int ch = g.get();
        g.seekp(0x200000);
        g.put(char(ch ^ 0x55));
      }
      Layout l;
      l.paths.game = scratch / "tu-game";
      l.paths.update = scratch / "tu-update";
      l.paths.user = scratch / "tu-user";
      for (const fs::path& p : {l.paths.game, l.paths.update, l.paths.user}) fs::remove_all(p, ec);
      ScanResult both;
      ScanPaths({good_tu, bad_tu}, inv, both, nullptr, {});
      const bool bad_first = both.ForSource("fm4.tu8") && DisplayPath(both.ForSource("fm4.tu8")->path) == DisplayPath(bad_tu);
      std::vector<InstallItem> items = PlanInstall(ComputeState(inv, l, both));
      std::atomic<bool> no{false};
      const bool prepared = PrepareInstall(items, &err);
      InstallOutcome o = InstallPackagesWithAlternatives(items, l, no, {}, [&](const InstallItem& bad, InstallItem& next) {
        return RejectAndNext(both, bad, next);
      });
      bool named = false;
      for (const FoundFile& f : both.files) {
        named |= DisplayPath(f.path) == DisplayPath(bad_tu) && f.problem.find(DisplayPath(bad_tu)) != std::string::npos;
      }
      Check(bad_first && prepared && items.size() == 1 && o.status == InstallStatus::kDone && o.installed == 1 &&
                fs::exists(l.paths.update / "default.xexp", ec) && named,
            "two update copies, the one found last damaged: it is refused and named, the good one installed " + o.error +
                (bad_first ? "" : " [the damaged copy wasn't the one picked first]") + (named ? "" : " [not named]") +
                " [" + std::to_string(items.size()) + " items, " + std::to_string(o.installed) + " installed]");
      // The damaged one alone: refused, and the outcome names the very file it checked.
      fs::remove_all(l.paths.update, ec);
      ScanResult only;
      ScanPaths({bad_tu}, inv, only, nullptr, {});
      std::vector<InstallItem> one = PlanInstall(ComputeState(inv, l, only));
      PrepareInstall(one, &err);
      InstallOutcome ob = InstallPackagesWithAlternatives(one, l, no, {}, [&](const InstallItem& bad, InstallItem& next) {
        return RejectAndNext(only, bad, next);
      });
      Check(ob.status == InstallStatus::kFailed && DisplayPath(ob.failed_path) == DisplayPath(bad_tu) && ob.error.find("SHA-1") != std::string::npos,
            "the damaged copy alone: refused, the file it checked named (" + DisplayPath(ob.failed_path) + ") " + ob.error +
                " [status " + std::to_string(int(ob.status)) + "]");
      for (const fs::path& p : {l.paths.game, l.paths.update, l.paths.user, bad_tu.parent_path()}) fs::remove_all(p, ec);
    }
    // A synthetic "image" of known SHA-1 (crossing the 8 MB read chunks) through InstallDisc1's check.
    const fs::path img = scratch / "synthetic.iso";
    std::vector<uint8_t> bytes(20 * 1024 * 1024 + 12345);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 2654435761u >> 13);
    std::ofstream(img, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    const std::string want = ToHex(Sha1::Of(bytes.data(), bytes.size()));
    Layout l;
    l.paths.game = scratch / "game-synthetic";
    InstallItem it;
    it.kind = InstallItem::Kind::kDisc1;
    it.package = img;
    it.sha1 = want;
    std::string e1, e2;
    InstallDisc1(it, l, [](uint64_t, const char*) {}, &e1);
    it.sha1 = std::string(40, '0');
    InstallDisc1(it, l, [](uint64_t, const char*) {}, &e2);
    Check(HashFile(img, {}) == want && e1.find("SHA-1") == std::string::npos &&
              e2.find("this file " + want) != std::string::npos,
          "the image check hashes the whole file (" + want.substr(0, 12) + "...)");
    fs::remove(img, ec);
    fs::remove_all(l.paths.game, ec);
    // The real Disc 1 image, read only: its SHA-1 as the install computes it.
    const fs::path iso = repo / "Game Files" / "Forza 4 [NTSCU][DVD1].iso";
    const InventorySource* src = inv.Find("fm4.disc1");
    if (fs::exists(iso, ec) && src) {
      Check(HashFile(iso, {}) == src->sha1, "Disc 1 image: its whole SHA-1 is the inventory's (" + src->sha1.substr(0, 12) + "...)");
    }
  }

  // An extracted Disc 1 / update checked file by file against the originals' lists (a tester's
  // Disc 1 had its Media\RenderScenarios\12-Car_*.xml changed). Refused when anything differs.
  if (const fs::path disc1 = repo / "data" / "extracted" / "disc1"; fs::exists(disc1 / "default.xex", ec)) {
    const InventorySource* d1 = inv.Find("fm4.disc1");
    const InventorySource* tu = inv.Find("fm4.tu8");
    Check(d1 && d1->files.size() > 4000 && QuickCheckPackFolder(*d1, disc1).ok(),
          "Disc 1's file list: " + std::to_string(d1 ? d1->files.size() : 0) + " files; data\\extracted\\disc1 passes");
    const fs::path tu_dir = repo / "data" / "update" / "tu00000008" / "disc001";
    Check(tu && tu->files.size() >= 3 && (!fs::exists(tu_dir, ec) || QuickCheckPackFolder(*tu, tu_dir).ok()),
          "the update's file list: " + std::to_string(tu ? tu->files.size() : 0) + " files");
    // A small Disc 1 for the test: default.xex and the four render scenarios, with an inventory whose
    // Disc 1 list is those five files' entries of the real list.
    Inventory small = inv;
    InventorySource* sd = nullptr;
    for (InventorySource& s : small.sources) {
      if (s.id == "fm4.disc1") sd = &s;
    }
    const std::vector<std::string> keep = {"default.xex", "Media/RenderScenarios/12-Car_PreRace.xml",
                                           "Media/RenderScenarios/12-Car_321_and_PostRace.xml",
                                           "Media/RenderScenarios/12-Car_Race.xml", "Media/RenderScenarios/12-Car_Replay.xml"};
    std::vector<PackFile> five;
    for (const PackFile& f : d1->files) {
      for (const std::string& k : keep) {
        if (LowerAscii(f.path) == LowerAscii(k)) five.push_back(f);
      }
    }
    sd->files = five;
    const fs::path fake = scratch / "disc1 (extracted)";
    fs::remove_all(fake, ec);
    for (const PackFile& f : five) {
      fs::create_directories((fake / PathFromUtf8(f.path)).parent_path(), ec);
      fs::copy_file(disc1 / PathFromUtf8(f.path), fake / PathFromUtf8(f.path), ec);
    }
    std::ofstream(fake / "readme from the dumper.txt") << "not the disc's\n";
    auto scan_disc1 = [&]() {
      ScanResult r;
      ScanPaths({fake}, small, r, nullptr, {});
      for (const FoundFile& f : r.files) {
        if (f.source_id == "fm4.disc1") return f;
      }
      return FoundFile{};
    };
    auto install = [&](PackFolderCheck* check) {
      Layout l;
      l.paths.game = scratch / "game-disc1";
      fs::remove_all(l.paths.game, ec);
      InstallItem it;
      it.kind = InstallItem::Kind::kDisc1;
      it.package = fake;
      it.src = sd;
      std::string e;
      const bool ok = InstallDisc1(it, l, [](uint64_t, const char*) {}, &e, check);
      const bool copied = fs::exists(l.paths.game / "Media" / "RenderScenarios" / "12-Car_Race.xml", ec) &&
                          !fs::exists(l.paths.game / "readme from the dumper.txt", ec);
      fs::remove_all(l.paths.game, ec);
      return ok && copied;
    };
    const FoundFile clean = scan_disc1();
    PackFolderCheck c0;
    Check(clean.source_id == "fm4.disc1" && clean.problem.empty() && install(&c0),
          "a clean extracted Disc 1: found and installed (the extra file left out)");
    const fs::path race = fake / "Media" / "RenderScenarios" / "12-Car_Race.xml";
    {
      std::fstream g(race, std::ios::binary | std::ios::in | std::ios::out);
      g.seekg(0, std::ios::end);
      const std::streamoff end = g.tellg();
      g.seekg(end / 2);
      const int ch = g.get();
      g.seekp(end / 2);
      g.put(char(ch ^ 1));
    }
    PackFolderCheck c1;
    const FoundFile same_size = scan_disc1();
    Check(same_size.problem.empty() && !install(&c1) && c1.different.size() == 1 &&
              c1.Describe("the original disc").find("12-Car_Race.xml differs from the original disc") != std::string::npos,
          "one changed byte: refused when installing (\"" + c1.Describe("the original disc") + "\")");
    std::ofstream(race, std::ios::binary | std::ios::app) << "x";
    PackFolderCheck c2;
    const FoundFile longer = scan_disc1();
    Check(longer.problem.find("12-Car_Race.xml differs from the original disc") != std::string::npos && !install(&c2),
          "a file of another size: refused when found (\"" + longer.problem + "\")");
    fs::copy_file(disc1 / "Media" / "RenderScenarios" / "12-Car_Race.xml", race, fs::copy_options::overwrite_existing, ec);
    fs::remove(fake / "Media" / "RenderScenarios" / "12-Car_Replay.xml", ec);
    PackFolderCheck c3;
    const FoundFile missing = scan_disc1();
    Check(missing.problem.find("12-Car_Replay.xml is missing") != std::string::npos && !install(&c3) &&
              c3.missing.size() == 1,
          "a missing file: refused (\"" + missing.problem + "\")");
    ContentState st_missing;
    {
      ScanResult r;
      ScanPaths({fake}, small, r, nullptr, {});
      st_missing = ComputeState(small, Layout{}, r);
    }
    const SourceState* row = st_missing.Find("fm4.disc1");
    Check(row && row->light == Light::kNotFound && !row->problem.empty() && !row->problem_details.empty(),
          "a refused Disc 1 folder: the row says why, the files behind Details");
    fs::remove_all(fake, ec);
  } else {
    std::printf("skip  data\\extracted\\disc1 not here\n");
  }

  // An extracted Disc 2's default.xex (FM4, media 0F5C87F9, disc 2 of 2) is Disc 2, not another edition.
  if (const fs::path xex2 = repo / "data" / "extracted" / "disc2" / "default.xex"; fs::exists(xex2, ec)) {
    ScanResult scan;
    ScanPaths({xex2}, inv, scan, nullptr, {});
    Check(scan.files.size() == 1 && scan.files[0].note.empty() && scan.files[0].label == "Forza Motorsport 4, Disc 2",
          "Disc 2's default.xex: \"" + (scan.files.empty() ? std::string() : scan.files[0].label + scan.files[0].note) + "\"");
  } else {
    std::printf("skip  data\\extracted\\disc2\\default.xex not here\n");
  }

  // The other prints of Disc 1: recognised by the media id, the title
  // update only for the original's program, no Disc 2 for the Essentials Edition, an unknown print refused, two
  // prints never mixed. Made-up images and folders; the inventory's real facts.
  {
    struct Want {
      uint32_t media;
      const char* id;
      bool update, disc2;
    };
    const Want wants[] = {{0x26FF1101, "fm4.disc1", true, true},      {0x633772A0, "fm4.disc1.jp", true, true},
                          {0x61D62D9F, "fm4.disc1.eu", true, true},   {0x33E7B39F, "fm4.disc1.rev1", false, true},
                          {0x42C67824, "fm4.disc1.eurev1", false, true}, {0x667CF577, "fm4.disc1.ess", false, false}};
    // (5 prints of Disc 1, and the European disc's final title update)
    bool all = inv.editions.size() == 6 && inv.UpdateEdition("fm4.tu8", 0x61D62D9F) == &inv.editions.back();
    std::string got;
    for (const Want& w : wants) {
      const InventorySource* e = inv.Disc1Edition(w.media);
      all = all && e && e->id == w.id && e->needs_update == w.update && e->has_disc2 == w.disc2 && !e->short_name.empty();
      got += std::string(e ? e->id : "none") + " ";
    }
    Check(all && !inv.Disc1Edition(0x33D8A9EF) && !inv.Disc1Edition(0),
          "editions: each media id is its print, with its title update and Disc 2 needs; an unknown id none (" + got + ")");
    // The file lists: the original's without $SystemUpdate, the executables replaced (Rev 1: its 34 files;
    // Essentials and the European Rev 1: Rev 1's with their own executables and AvatarAwards; Essentials' 1.sku).
    const InventorySource* us = inv.Find("fm4.disc1");
    auto file = [](const InventorySource* s, const std::string& path) -> const PackFile* {
      for (const PackFile& f : s->files) {
        if (LowerAscii(f.path) == LowerAscii(path)) return &f;
      }
      return nullptr;
    };
    if (us && !us->files.empty()) {
      size_t su = 0;
      for (const PackFile& f : us->files) su += f.path.rfind("$SystemUpdate/", 0) == 0;
      const InventorySource* jp = inv.FindEdition("fm4.disc1.jp");
      const InventorySource* rev1 = inv.FindEdition("fm4.disc1.rev1");
      const InventorySource* ess = inv.FindEdition("fm4.disc1.ess");
      const InventorySource* eur1 = inv.FindEdition("fm4.disc1.eurev1");
      const bool lists = jp && rev1 && ess && eur1 && jp->files.size() == us->files.size() - su &&
                         file(jp, "default.xex")->sha1 == "8be79b7271c2a34649c239e6891a84b12f6ef751" &&
                         file(jp, "Media/db/gamedb.slt")->sha1 == file(us, "Media/db/gamedb.slt")->sha1 &&
                         !file(jp, "$SystemUpdate/natalsu.xex") && rev1->files.size() == us->files.size() - su + 4 &&
                         file(rev1, "Media/tracks/LeMans/patch_bin.zip") &&
                         file(rev1, "Media/db/gamedb.slt")->sha1 != file(us, "Media/db/gamedb.slt")->sha1 &&
                         ess->files.size() == rev1->files.size() + 1 && file(ess, "Media/1.sku") &&
                         file(ess, "Media/1.sku")->size == 0 &&
                         file(ess, "Media/db/gamedb.slt")->sha1 == file(rev1, "Media/db/gamedb.slt")->sha1 &&
                         file(eur1, "AvatarAwards")->sha1 != file(rev1, "AvatarAwards")->sha1 &&
                         eur1->files.size() == rev1->files.size();
      Check(lists, "editions: file lists resolved (Japan " + std::to_string(jp ? jp->files.size() : 0) + ", Rev 1 " +
                       std::to_string(rev1 ? rev1->files.size() : 0) + ", Essentials " +
                       std::to_string(ess ? ess->files.size() : 0) + ")");
    }

    // Made-up discs of each print: found as Disc 1, that edition; an unknown print named, not used.
    const fs::path ed_dir = scratch / "editions";
    fs::remove_all(ed_dir, ec);
    fs::create_directories(ed_dir, ec);
    auto image = [&](const std::string& name, uint32_t media, uint8_t discs) {
      const fs::path p = ed_dir / (name + ".iso");
      const std::vector<uint8_t> img =
          MakeXiso({{"default.xex", FakeXex(media, 1, discs)}, {"Media/readme.txt", std::vector<uint8_t>(5000, 'r')}});
      std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(img.data()), std::streamsize(img.size()));
      return p;
    };
    const fs::path jp_iso = image("jp", 0x633772A0, 2), rev1_iso = image("rev1", 0x33E7B39F, 2),
                   ess_iso = image("ess", 0x667CF577, 1), cn_iso = image("cn", 0x33D8A9EF, 2);
    auto scan_of = [&](const std::vector<fs::path>& paths) {
      ScanResult r;
      ScanPaths(paths, inv, r, nullptr, {});
      return r;
    };
    const ScanResult s_jp = scan_of({jp_iso}), s_ess = scan_of({ess_iso}), s_cn = scan_of({cn_iso});
    const FoundFile* f_jp = s_jp.ForSource("fm4.disc1");
    const FoundFile* f_ess = s_ess.ForSource("fm4.disc1");
    Check(f_jp && f_jp->edition == "fm4.disc1.jp" && f_ess && f_ess->edition == "fm4.disc1.ess" &&
              !s_cn.ForSource("fm4.disc1") && s_cn.files.size() == 1 && s_cn.files[0].unknown_print &&
              s_cn.files[0].note == "a Forza Motorsport 4 disc FM4ever doesn't know (media ID 33D8A9EF)",
          "editions: an image is its print by its default.xex (Japan, Essentials); an unknown print is named, not used");
    UnknownPrintTests(inv, ed_dir);

    // FM3's Ultimate Collection Disc 1 (fm3.disc1.uc: same_as fm3.disc1, its own media id): found as FM3's Disc 1,
    // that edition, from the image and from a zip known by its CRC-32; it gives what Disc 1 gives (its ported cars and
    // tracks are offered), and the converter is told it is Disc 1. The original stays the original.
    {
      Layout el;  // an install with nothing in it
      el.paths.game = ed_dir / "fm3game";
      el.paths.update = ed_dir / "fm3update";
      el.paths.user = ed_dir / "fm3user";
      const InventorySource* uc = inv.Find("fm3.disc1.uc");
      Check(uc && uc->same_as == "fm3.disc1" && uc->media_id == 0x6F74359D && uc->crc32 && uc->size == inv.Find("fm3.disc1")->size,
            "editions: the inventory knows FM3's Ultimate Collection Disc 1 as another edition of FM3's Disc 1");
      auto fm3_image = [&](const std::string& name, uint32_t media) {
        const fs::path p = ed_dir / (name + ".iso");
        const std::vector<uint8_t> img = MakeXiso(
            {{"default.xex", FakeXex(media, 1, 2, kTitleFm3)}, {"Media/readme.txt", std::vector<uint8_t>(5000, 'r')}});
        std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(img.data()), std::streamsize(img.size()));
        return p;
      };
      const fs::path orig_iso = fm3_image("fm3_d1", 0x0CC8C158), uc_iso = fm3_image("fm3uc_d1", 0x6F74359D);
      const ScanResult s_orig = scan_of({orig_iso}), s_uc = scan_of({uc_iso});
      const FoundFile* f_orig = s_orig.ForSource("fm3.disc1");
      const FoundFile* f_uc = s_uc.ForSource("fm3.disc1");
      Check(f_orig && f_orig->edition.empty() && f_uc && f_uc->edition == "fm3.disc1.uc" && !s_uc.ForSource("fm3.disc1.uc"),
            "editions: an FM3 Disc 1 image is the original or the Ultimate Collection's by its default.xex");
      const ContentState st_orig = ComputeState(inv, el, s_orig), st_uc = ComputeState(inv, el, s_uc);
      const SourceState* row_uc = st_uc.Find("fm3.disc1");
      const SourceState* row_orig = st_orig.Find("fm3.disc1");
      Check(row_uc && !row_uc->found.empty() && row_uc->found_edition && row_uc->found_edition->id == "fm3.disc1.uc" &&
                !st_uc.Find("fm3.disc1.uc")->found.empty() && st_uc.Found("fm3.disc1") && row_orig &&
                !row_orig->found.empty() && !row_orig->found_edition && st_orig.Find("fm3.disc1.uc")->found.empty() &&
                !IsPortSourceRow(*uc),
            "editions: the Ultimate Collection's Disc 1 lights FM3 Disc 1's row as that edition (no row of its own); the "
            "original's leaves the edition not found");
      const ConvertPlan p_orig = PlanConversion(inv, st_orig, {}), p_uc = PlanConversion(inv, st_uc, {});
      auto keys = [](const ConvertPlan& p) {
        std::set<std::string> k;
        for (const InventoryTrack* t : p.tracks) k.insert(t->key);
        return k;
      };
      const std::string json = ConvertSourcesJson(inv, st_uc, el, p_uc);
      // the converter's line for fm3.disc1 (the scan's path may carry the \\?\ prefix)
      const size_t at = json.find("{\"id\": \"fm3.disc1\", \"path\": ");
      const std::string line = at == std::string::npos ? std::string() : json.substr(at, json.find('\n', at) - at);
      Check(p_uc.cars.size() == p_orig.cars.size() && !p_uc.cars.empty() && keys(p_uc) == keys(p_orig) &&
                keys(p_uc).count("newyork") && keys(p_uc).count("lemansbugatti") &&
                line.find("fm3uc_d1.iso") != std::string::npos,
            "editions: it gives what FM3 Disc 1 gives (" + std::to_string(p_uc.cars.size()) + " cars, " +
                std::to_string(p_uc.tracks.size()) + " tracks), and the converter reads it as fm3.disc1");
      // zipped, known by its CRC-32 (the made-up image's, for the test): no reading at the scan, the same answer
      Inventory known_uc = inv;
      std::vector<uint8_t> uc_bytes = ReadAll(uc_iso);
      for (InventorySource& s : known_uc.sources) {
        if (s.id == "fm3.disc1.uc") {
          s.crc32 = uint32_t(mz_crc32(MZ_CRC32_INIT, uc_bytes.data(), uc_bytes.size()));
          s.size = uc_bytes.size();
        }
      }
      const fs::path uc_zip = ed_dir / "fm3uc_d1.zip";
      Check(WriteZip(uc_zip, {{"FM3 UC Disc 1.iso", uc_bytes, 8}}, false), "editions: write the zipped Ultimate Collection disc");
      ScanResult s_zip;
      ScanPaths({uc_zip}, known_uc, s_zip, nullptr, {});
      const FoundFile* f_zip = s_zip.ForSource("fm3.disc1");
      const ContentState st_zip = ComputeState(known_uc, el, s_zip);
      Check(f_zip && f_zip->edition == "fm3.disc1.uc" && f_zip->member == "FM3 UC Disc 1.iso" &&
                !st_zip.Find("fm3.disc1.uc")->found.empty() && st_zip.Find("fm3.disc1")->found_edition &&
                st_zip.Find("fm3.disc1")->found_edition->id == "fm3.disc1.uc",
            "editions: the zipped Ultimate Collection Disc 1 known by its CRC-32 is that edition of FM3 Disc 1");
    }

    // FM1's disc (an original-Xbox image: no default.xex): known by the title id in an .xbe at its root, every file
    // a build reads there at its size. Made-up small files in a copy of the inventory; the real image is run by
    // a development check.
    {
      Inventory known = inv;
      InventorySource* fm1 = nullptr;
      for (InventorySource& s : known.sources) {
        if (s.id == "fm1.disc") fm1 = &s;
      }
      Check(fm1 != nullptr, "FM1 disc: the row is in the inventory");
      if (fm1) {
        fm1->files = {{"media/cabs/Mega.ca2", 3000, std::string(40, 'a')}, {"media/Tracks/Tokyo/QuickPreview1.xb2", 5000, std::string(40, 'b')}};
        const std::vector<uint8_t> mega(3000, 'm'), xb2(5000, 'x');
        using Files = std::vector<std::pair<std::string, std::vector<uint8_t>>>;
        const Files whole = {{"default.xbe", FakeXbe(0x584C8014)}, {"Forza.xbe", FakeXbe(kTitleFm1)},
                             {"media/cabs/Mega.ca2", mega}, {"media/Tracks/Tokyo/QuickPreview1.xb2", xb2}};
        auto write_image = [&](const std::string& name, const Files& files) {
          const fs::path p = ed_dir / (name + ".iso");
          const std::vector<uint8_t> img = MakeXiso(files);
          std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(img.data()), std::streamsize(img.size()));
          return p;
        };
        auto scan_known = [&](const std::vector<fs::path>& paths) {
          ScanResult r;
          ScanPaths(paths, known, r, nullptr, {});
          return r;
        };
        Layout fl;
        fl.paths.game = ed_dir / "fm1game";
        fl.paths.update = ed_dir / "fm1update";
        fl.paths.user = ed_dir / "fm1user";
        auto offered = [&](const ScanResult& r) {
          const ContentState cs = ComputeState(known, fl, r);
          for (const InventoryTrack* t : PlanConversion(known, cs, {}).tracks) {
            if (t->key == "tokyo") return true;
          }
          return false;
        };
        std::vector<uint8_t> head = FakeXbe(kTitleFm1);
        uint32_t title = 0;
        Check(ParseXbeTitle(head.data(), head.size(), &title) && title == kTitleFm1 && !ParseXbeTitle(head.data(), 0x100, &title),
              "FM1 disc: an .xbe's title id from its certificate; a cut-off header is none");
        head[0] = 'Y';
        Check(!ParseXbeTitle(head.data(), head.size(), &title), "FM1 disc: no XBEH, no .xbe");

        const ScanResult good = scan_known({write_image("fm1_whole", whole)});
        const FoundFile* f = good.ForSource("fm1.disc");
        const ContentState cs = ComputeState(known, fl, good);
        Check(f && f->problem.empty() && f->kind == FoundKind::kDiscImage && cs.Found("fm1.disc") && cs.Find("fm1.disc")->light == Light::kFound &&
                  offered(good),
              "FM1 disc: the whole image is found by its Forza.xbe, Tokyo Circuit offered, no FM3 anywhere");

        Files partial = whole;
        partial.pop_back();
        const ScanResult no_file = scan_known({write_image("fm1_partial", partial)});
        const ContentState cs_no = ComputeState(known, fl, no_file);
        Check(!no_file.ForSource("fm1.disc") && !offered(no_file) &&
                  cs_no.Find("fm1.disc")->problem.find("QuickPreview1.xb2") != std::string::npos &&
                  cs_no.Find("fm1.disc")->problem.find("is missing") != std::string::npos,
              "FM1 disc: a file gone, refused and said why: " + cs_no.Find("fm1.disc")->problem);

        Files cut = whole;
        cut.back().second.resize(4000);
        const ScanResult short_file = scan_known({write_image("fm1_cut", cut)});
        Check(!short_file.ForSource("fm1.disc") && !offered(short_file) &&
                  ComputeState(known, fl, short_file).Find("fm1.disc")->problem.find("differs from the original disc") != std::string::npos,
              "FM1 disc: a file of another size, refused");

        Files other = whole;
        other[1].second = FakeXbe(0x4D530099);
        const ScanResult other_game = scan_known({write_image("fm1_other", other)});
        Check(!other_game.ForSource("fm1.disc") && other_game.files.size() == 1 && other_game.files[0].source_id.empty(),
              "FM1 disc: an .xbe of another title is no FM1 disc");

        // an extracted disc: the folder, whole and with a file gone
        const fs::path dir = ed_dir / "fm1_folder";
        fs::create_directories(dir / "media" / "cabs");
        fs::create_directories(dir / "media" / "Tracks" / "Tokyo");
        auto put = [&](const fs::path& p, const std::vector<uint8_t>& d) {
          std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
        };
        put(dir / "Forza.xbe", FakeXbe(kTitleFm1));
        put(dir / "default.xbe", FakeXbe(0x584C8014));
        put(dir / "media" / "cabs" / "Mega.ca2", mega);
        put(dir / "media" / "Tracks" / "Tokyo" / "QuickPreview1.xb2", xb2);
        const ScanResult folder = scan_known({dir});
        const FoundFile* ff = folder.ForSource("fm1.disc");
        Check(ff && fs::equivalent(ff->path, dir) && offered(folder), "FM1 disc: an extracted folder is found by its Forza.xbe");
        std::error_code rec;
        fs::remove(dir / "media" / "cabs" / "Mega.ca2", rec);
        const ScanResult holed = scan_known({dir});
        Check(!holed.ForSource("fm1.disc") && !offered(holed) &&
                  ComputeState(known, fl, holed).Find("fm1.disc")->problem.find("Mega.ca2") != std::string::npos,
              "FM1 disc: an extracted folder with a file gone, refused");

        // zipped: by the CRC-32 the zip stores, without reading it; an unknown CRC, by reading it
        std::vector<uint8_t> img = ReadAll(ed_dir / "fm1_whole.iso");
        const fs::path zip = ed_dir / "fm1_whole.zip";
        Check(WriteZip(zip, {{"FM1.iso", img, 8}}, false), "FM1 disc: write the zipped image");
        const ScanResult read_zip = scan_known({zip});
        const FoundFile* zr = read_zip.ForSource("fm1.disc");
        Check(zr && zr->member == "FM1.iso" && offered(read_zip), "FM1 disc: a zipped image, read through for its Forza.xbe");
        fm1->crc32 = uint32_t(mz_crc32(MZ_CRC32_INIT, img.data(), img.size()));
        fm1->size = img.size();
        const ScanResult crc_zip = scan_known({zip});
        const FoundFile* zc = crc_zip.ForSource("fm1.disc");
        Check(zc && zc->member == "FM1.iso" && offered(crc_zip), "FM1 disc: a zipped image known by its CRC-32");
      }
    }

    // The title update and Disc 2 by the print found, and the plan.
    FoundFile tu_found;
    tu_found.path = ed_dir / "tu00000008_00000000";
    tu_found.kind = FoundKind::kTitleUpdate;
    tu_found.source_id = "fm4.tu8";
    Layout el;
    el.paths.game = ed_dir / "game";
    el.paths.update = ed_dir / "update";
    el.paths.user = ed_dir / "user";
    auto with_tu = [&](ScanResult r) {
      r.files.push_back(tu_found);
      return r;
    };
    auto planned = [](const std::vector<InstallItem>& items, const char* id) -> const InstallItem* {
      for (const InstallItem& it : items) {
        if (it.source_id == id) return &it;
      }
      return nullptr;
    };
    {
      const ContentState st = ComputeState(inv, el, with_tu(s_jp));
      const std::vector<InstallItem> items = PlanInstall(st);
      const InstallItem* d1 = planned(items, "fm4.disc1");
      Check(st.NeedsUpdate() && st.Find("fm4.tu8")->light == Light::kFound && planned(items, "fm4.tu8") && d1 && d1->src &&
                d1->src->id == "fm4.disc1.jp" && d1->display_name == "Forza Motorsport 4, Disc 1 (Japan)" &&
                st.Find("fm4.disc2")->light == Light::kNotFound,
            "editions: the Japanese disc takes the US title update and needs Disc 2; it installs checked as itself");
    }
    {
      const ContentState st = ComputeState(inv, el, with_tu(scan_of({rev1_iso})));
      const std::vector<InstallItem> items = PlanInstall(st);
      const SourceState* tu = st.Find("fm4.tu8");
      Check(!st.NeedsUpdate() && tu->not_needed && tu->light == Light::kInstalled && !planned(items, "fm4.tu8") &&
                planned(items, "fm4.disc1") && st.Find("fm4.disc2")->light == Light::kNotFound,
            "editions: Rev 1 has the title update built in: not needed, not installed though found; Disc 2 still needed");
    }
    {
      const ContentState st = ComputeState(inv, el, s_ess);
      const SourceState* d2 = st.Find("fm4.disc2");
      const SourceState* p1 = st.Find("fm4.pack.1");
      Check(!st.NeedsDisc2() && d2->not_needed && d2->light == Light::kInstalled && st.Find("fm4.tu8")->not_needed &&
                p1 && p1->light == Light::kNotFound,
            "editions: the Essentials Edition needs no Disc 2 and no title update (the packs stay optional)");
    }

    // Installing: the print's list checks the image; the title update follows the print.
    Inventory small = inv;
    InventorySource* jp_small = nullptr;
    InventorySource* rev1_small = nullptr;
    for (InventorySource& e : small.editions) {
      if (e.id == "fm4.disc1.jp") jp_small = &e;
      if (e.id == "fm4.disc1.rev1") rev1_small = &e;
    }
    const std::vector<uint8_t> readme(5000, 'r');
    auto small_list = [&](uint32_t media, uint8_t discs) {
      const std::vector<uint8_t> x = FakeXex(media, 1, discs);
      return std::vector<PackFile>{{"default.xex", x.size(), ToHex(Sha1::Of(x.data(), x.size()))},
                                   {"Media/readme.txt", readme.size(), ToHex(Sha1::Of(readme.data(), readme.size()))}};
    };
    jp_small->files = small_list(0x633772A0, 2);
    rev1_small->files = small_list(0x33E7B39F, 2);
    auto install_all = [&](const ScanResult& scan, std::string* why) {
      std::vector<InstallItem> items = PlanInstall(ComputeState(small, el, scan));
      std::vector<InstallItem> picked;
      for (const InstallItem& it : items) {
        if (it.kind != InstallItem::Kind::kPackage) picked.push_back(it);
      }
      std::string e;
      if (!PrepareInstall(picked, &e)) {
        *why = e;
        return false;
      }
      std::atomic<bool> no{false};
      const InstallOutcome o = InstallPackages(picked, el, no, {});
      *why = o.error;
      return o.status == InstallStatus::kDone;
    };
    auto fake_update = [&]() {
      fs::create_directories(el.paths.update, ec);
      for (const char* n : {"default.xexp", "media.zip", "XMediaFacade_default.xexp", "SpeechFacade_default.xexp"}) {
        std::ofstream(el.paths.update / n) << n;
      }
    };
    for (const fs::path& p : {el.paths.game, el.paths.update, el.paths.user}) fs::remove_all(p, ec);
    fake_update();  // an update installed earlier (the patches go next to the new executables)
    std::string why;
    ScanResult s_jp_small;
    ScanPaths({jp_iso}, small, s_jp_small, nullptr, {});
    const bool jp_in = install_all(s_jp_small, &why) && fs::exists(el.paths.game / "Media" / "readme.txt", ec) &&
                       fs::exists(el.paths.game / "default.xexp", ec) && fs::exists(el.paths.game / "XMediaFacade_default.xexp", ec);
    const ContentState jp_state = ComputeState(small, el, ScanResult{});
    Check(jp_in && jp_state.disc1_edition && jp_state.disc1_edition->id == "fm4.disc1.jp" &&
              InstalledDisc1Edition(small, el) == jp_state.disc1_edition && jp_state.Find("fm4.tu8")->light == Light::kInstalled &&
              !jp_state.Find("fm4.tu8")->not_needed,
          "editions: a Japanese image installed by its own list; the installed update's patches beside its executables " + why);
    // A Disc 1 of another print beside the installed one: named, never planned.
    {
      const ContentState st = ComputeState(small, el, scan_of({rev1_iso}));
      const SourceState* d1 = st.Find("fm4.disc1");
      Check(d1->light == Light::kInstalled && d1->other_edition && d1->other_edition->id == "fm4.disc1.rev1" &&
                st.disc1_edition->id == "fm4.disc1.jp" && st.NeedsUpdate() && !planned(PlanInstall(st), "fm4.disc1"),
            "editions: another print's Disc 1 beside the installed Japanese one is named and not used (never mixed)");
    }
    // Rev 1 over an empty game folder with an update left from before: the update goes.
    fs::remove_all(el.paths.game, ec);
    fake_update();
    ScanResult s_rev1_small;
    ScanPaths({rev1_iso}, small, s_rev1_small, nullptr, {});
    const bool rev1_in = install_all(with_tu(s_rev1_small), &why);
    const ContentState rev1_state = ComputeState(small, el, ScanResult{});
    Check(rev1_in && !fs::exists(el.paths.update, ec) && !fs::exists(el.paths.game / "default.xexp", ec) &&
              rev1_state.disc1_edition && rev1_state.disc1_edition->id == "fm4.disc1.rev1" &&
              rev1_state.Find("fm4.tu8")->not_needed,
          "editions: Rev 1 installed; an update installed before is removed, none goes on " + why);
    // A Japanese image holding another print's data (a file of Rev 1's): refused by the Japanese list.
    {
      fs::remove_all(el.paths.game, ec);
      const std::vector<uint8_t> mixed = MakeXiso(
          {{"default.xex", FakeXex(0x633772A0, 1, 2)}, {"Media/readme.txt", std::vector<uint8_t>(5000, 'R')}});
      const fs::path mixed_iso = ed_dir / "mixed.iso";
      std::ofstream(mixed_iso, std::ios::binary).write(reinterpret_cast<const char*>(mixed.data()), std::streamsize(mixed.size()));
      ScanResult sm;
      ScanPaths({mixed_iso}, small, sm, nullptr, {});
      std::vector<InstallItem> items = PlanInstall(ComputeState(small, el, sm));
      std::string e;
      PrepareInstall(items, &e);
      std::atomic<bool> no{false};
      const InstallOutcome o = InstallPackages(items, el, no, {});
      Check(o.status == InstallStatus::kFailed && !fs::exists(el.paths.game / "default.xex", ec) &&
                o.error.find("different: Media") != std::string::npos,
            "editions: an image mixing two prints' files is refused (" + o.error + ")");
    }
    // An extracted folder of the European disc: found as that print, checked by its list.
    {
      const fs::path eu_dir = ed_dir / "eu folder";
      fs::create_directories(eu_dir / "Media", ec);
      const std::vector<uint8_t> x = FakeXex(0x61D62D9F, 1, 2);
      std::ofstream(eu_dir / "default.xex", std::ios::binary).write(reinterpret_cast<const char*>(x.data()), std::streamsize(x.size()));
      ScanResult sf;
      ScanPaths({eu_dir}, inv, sf, nullptr, {});
      const FoundFile* f = sf.ForSource("fm4.disc1");
      bool flagged = false;
      for (const FoundFile& g : sf.files) flagged |= g.edition == "fm4.disc1.eu" && !g.problem.empty();
      Check(!f && flagged, "editions: an extracted European folder is that print, checked by its list (refused: files missing)");
    }

    // The game code: the .xexp files only for a print that takes the update; the facades' image size written up
    // to the tested build's.
    {
      GameBuildKit kit;
      kit.root = ed_dir / "kit";
      kit.codegen = kit.root / "bin" / "rexglue.exe";
      kit.config = kit.root / "config";
      kit.partitions = kit.root / "partition";
      fs::create_directories(kit.config, ec);
      std::ofstream(kit.config / "hooks.toml") << "\n";
      fs::create_directories(kit.partitions, ec);
      for (const GameModule& m : kGameModules) std::ofstream(kit.partitions / (std::string(m.dir) + ".json")) << "{}";
      const fs::path game = ed_dir / "codegen-game";
      fs::create_directories(game, ec);
      for (const char* n : {"default.xex", "XMediaFacade_default.xex", "SpeechFacade_default.xex"}) std::ofstream(game / n) << n;
      std::string e1, e2;
      std::vector<std::string> cmd;
      const bool rev1_ok = PrepareCodegen(kit, game, ed_dir / "work", &cmd, &e1, false);
      const bool us_refused = !PrepareCodegen(kit, game, ed_dir / "work", &cmd, &e2, true);
      Check(rev1_ok && us_refused && e2.find("default.xexp") != std::string::npos,
            "game code: no .xexp needed for a print with the update built in; required for the others (" + e2 + ")");
      // The generator writes every module, whatever its own stamp says.
      Check(cmd.size() == 4 && PathFromUtf8(cmd[0]) == kit.codegen && cmd[1] == "codegen" && cmd[2] == "--ignore-stamp" &&
                PathFromUtf8(cmd[3]) == ed_dir / "work" / "fm4" / "fm4_manifest.toml",
            "game code: the generator's command is codegen --ignore-stamp <manifest> (" +
                (cmd.empty() ? std::string() : cmd.back()) + ")");
      const fs::path gen = ed_dir / "generated";
      const char* sizes[] = {"0xF50000ull", "0x2B0000ull", "0x240000ull"};
      size_t k = 0;
      for (const GameModule& m : kGameModules) {
        fs::create_directories(gen / m.dir, ec);
        std::ofstream(gen / m.dir / "fm4_pch.h", std::ios::binary)
            << "#pragma once\r\n#define REX_IMAGE_BASE 0x88000000ull\r\n#define REX_IMAGE_SIZE " << sizes[k++]
            << "\r\n#define REX_CODE_BASE 0x88050000ull\r\n";
      }
      std::string e3;
      const bool normalized = NormalizeGeneratedImageSizes(gen, &e3);
      auto text = [&](const char* dir) {
        std::ifstream in(gen / dir / "fm4_pch.h", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      };
      Check(normalized && text("xmediafacade_default").find("#define REX_IMAGE_SIZE 0x360000ull\r\n#define REX_CODE_BASE") != std::string::npos &&
                text("speechfacade_default").find("REX_IMAGE_SIZE 0x2F0000ull\r\n") != std::string::npos &&
                text("default").find("REX_IMAGE_SIZE 0xF50000ull\r\n") != std::string::npos,
            "game code: the Rev 1 facades' image sizes written up to the tested build's " + e3);
    }
    fs::remove_all(ed_dir, ec);
  }

  // First-time setup: the disc images and the title update in Game Files\.
  const fs::path disc1_iso = repo / "Game Files" / "Forza 4 [NTSCU][DVD1].iso";
  const fs::path disc2_iso = repo / "Game Files" / "Forza 4 [NTSCU][DVD2].iso";
  const fs::path tu_pkg = repo / "Game Files" / "tu00000008_00000000";
  const bool full = argc > 3 && std::string(argv[3]) == "full";
  if (fs::exists(disc1_iso, ec) && fs::exists(disc2_iso, ec)) {
    XisoImage image;
    const bool opened = image.Open(disc1_iso, &err);
    const XisoEntry* xex = opened ? image.Find("default.xex") : nullptr;
    XexInfo info;
    std::vector<uint8_t> head(0x10000);
    const bool read = xex && image.ReadAt(image.OffsetOf(*xex), head.data(), head.size()) &&
                      ParseXexInfo(head.data(), head.size(), info);
    Check(read && info.media_id == 0x26FF1101 && info.title_id == kTitleFm4,
          "Disc 1 image: " + std::to_string(image.entries().size()) + " entries, default.xex media " +
              ToHex(reinterpret_cast<const uint8_t*>(&info.media_id), 4));
    ScanResult scan;
    ScanPaths({disc1_iso, disc2_iso, tu_pkg}, inv, scan, nullptr, {});
    std::set<std::string> ids;
    for (const FoundFile& f : scan.files) ids.insert(f.source_id);
    Check(ids.count("fm4.disc1") && ids.count("fm4.disc2") && ids.count("fm4.tu8") && ids.count("fm4.pack.1") &&
              ids.count("fm4.pack.4"),
          "scan of the discs and the update: disc 1, disc 2 with its 4 packs, the update");
    // A pack straight from inside the Disc 2 image, and the title update.
    Layout layout;
    layout.paths.user = scratch / "user";
    layout.paths.game = scratch / "game";
    layout.paths.update = scratch / "update";
    for (const fs::path& p : {layout.paths.user, layout.paths.game, layout.paths.update}) fs::remove_all(p, ec);
    fs::create_directories(layout.paths.game, ec);
    Layout probe = layout;
    ContentState st = ComputeState(inv, probe, scan);
    std::vector<InstallItem> items = PlanInstall(st);
    std::vector<InstallItem> picked;
    for (const InstallItem& item : items) {
      if (item.source_id == "fm4.pack.4" || item.source_id == "fm4.tu8" || (full && item.source_id == "fm4.disc1")) {
        picked.push_back(item);
      }
    }
    const bool prepared = PrepareInstall(picked, &err);
    std::atomic<bool> cancel{false};
    InstallOutcome out = InstallPackages(picked, layout, cancel, {});
    Check(prepared && out.status == InstallStatus::kDone, "install from the images: " +
                                                             std::to_string(out.installed) + " items " + out.error);
    std::string why;
    const bool pack_same = SameTree(ContentStore(layout) / "00000002" / "4d53091000000004",
                                    test_user / "0000000000000000" / "4D530910" / "00000002" / "4d53091000000004", &why);
    Check(pack_same, "Autovista pack from inside the Disc 2 image as the game installed it, " + why);
    const bool tu_same = SameTree(layout.paths.update, repo / "data" / "update" / "tu00000008" / "disc001", &why);
    Check(tu_same, "title update files as data\\update\\tu00000008\\disc001, " + why);
    if (full) {
      const bool disc_same = SameTree(layout.paths.game, repo / "data" / "extracted" / "disc1", &why);
      Check(disc_same, "Disc 1 (+ the update's .xexp files) as data\\extracted\\disc1, " + why);
    }
    // A wrong image is refused: the Disc 2 image offered as Disc 1.
    InstallItem wrong;
    wrong.kind = InstallItem::Kind::kDisc1;
    wrong.display_name = "Forza Motorsport 4, Disc 1";
    wrong.package = disc2_iso;
    wrong.sha1 = inv.Find("fm4.disc1")->sha1;
    std::string werr;
    const bool refused = !full || !InstallDisc1(wrong, layout, [](uint64_t, const char*) {}, &werr);
    Check(refused, "a wrong Disc 1 image is refused: " + werr.substr(0, 60));
    for (const fs::path& p : {layout.paths.user, layout.paths.game, layout.paths.update}) fs::remove_all(p, ec);
  } else {
    std::printf("skip  Game Files\\ disc images not here\n");
  }

  // The Xbox 360 save import: the player's original save (read only) into a scratch content root.
  const fs::path save_pkg = repo / "Original FM4 save" / "4D530910" / "00000001" / "ForzaProfile";
  if (fs::exists(save_pkg, ec)) {
    SaveInfo save;
    const bool inspected = InspectSave(save_pkg, save, &err);
    Check(inspected && save.xuid && !save.gamertag.empty(),
          "save: profile " + ToHex(reinterpret_cast<const uint8_t*>(&save.xuid), 8) + " (byte-reversed), " +
              std::to_string(save.bytes) + " bytes");
    ScanResult scan;
    ScanPaths({save_pkg}, inv, scan, nullptr, {});
    Check(scan.files.size() == 1 && scan.files[0].kind == FoundKind::kSave, "the scan names it a save");
    Layout layout;
    layout.paths.user = scratch / "user";
    fs::remove_all(layout.paths.user, ec);
    const bool imported = ImportSave(save, layout, &err);
    Check(imported && fs::exists(SaveFolder(layout, save) / "ForzaProfile", ec) &&
              fs::exists(SaveFolder(layout, save) / "PlayerDatabase", ec),
          "imported " + err);
    std::string again;
    Check(!ImportSave(save, layout, &again), "an existing save is never overwritten: " + again);
    auto profiles = SavedProfiles(layout);
    Check(profiles.size() == 1 && profiles[0].first == save.xuid && profiles[0].second == save.gamertag,
          "the imported profile is listed");
    const fs::path toml = scratch / "fm4.user.toml";
    {
      std::ofstream(toml, std::ios::binary) << "# hand\nfm4_fov_hood = 75\nuser_xuid = \"0123\"\n";
    }
    const bool set = SetPlayProfile(toml, save.xuid, save.gamertag, &err);
    Check(set && ReadPlayProfile(toml) == save.xuid, "play as: user_xuid written");
    std::ifstream t(toml);
    const std::string text((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
    t.close();
    Check(text.find("fm4_fov_hood = 75") != std::string::npos && text.find("0123") == std::string::npos,
          "other lines kept, the old profile line replaced");
    SetPlayProfile(toml, 0, "", &err);
    Check(ReadPlayProfile(toml) == 0, "play as: back to the default profile");
    fs::remove_all(layout.paths.user, ec);
    fs::remove(toml, ec);
    fs::path bak = toml;
    bak += ".bak";
    fs::remove(bak, ec);
  }

  // The Profile page's rules.
  {
    std::string why;
    Check(ValidGamertag("Speedy Driver 7", &why) && ValidGamertag("A", &why) && ValidGamertag("SpeedyDriver123", &why),
          "gamertags: valid names pass");
    Check(!ValidGamertag("", &why) && !ValidGamertag("1Speedy", &why) && !ValidGamertag("Speedy_Driver", &why) &&
              !ValidGamertag("SpeedyDriver1234", &why) && !ValidGamertag("Two  spaces", &why) &&
              !ValidGamertag("End ", &why) && !ValidGamertag("User", &why),
          "gamertags: empty, digit first, _, 16 long, double / end space, User refused");
    bool ok = true;
    for (int i = 0; i < 1000; ++i) {
      const uint64_t x = NewXuid();
      ok &= (x >> 48) == 0xE000 && (x & 0x00C0000000000000ull) == 0 && x != kDefaultXuid;
    }
    Check(ok, "new XUIDs: E000..., the 0x00C0000000000000 bits clear");
  }

  // The game's language: 16 distinct pairs, read back as the game loads its two files, written into
  // fm4.user.toml with its other lines kept.
  {
    bool distinct = kGameLanguageCount == 16;
    for (size_t i = 0; i < kGameLanguageCount; ++i) {
      for (size_t k = i + 1; k < kGameLanguageCount; ++k) {
        distinct &= kGameLanguages[i].language != kGameLanguages[k].language ||
                    kGameLanguages[i].country != kGameLanguages[k].country;
        distinct &= std::string(kGameLanguages[i].name) < kGameLanguages[k].name;  // alphabetical
      }
    }
    Check(distinct, "languages: 16 entries, alphabetical, each its own (language, country)");
    const fs::path dir = scratch / "language";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path base = dir / "fm4.toml", user = dir / "fm4.user.toml";
    uint32_t l = 0, c = 0;
    Check(ReadGameLanguage(base, user, &l, &c) == int(kDefaultGameLanguage) && l == 1 && c == 103,
          "languages: no files, English (US) (the SDK's defaults)");
    std::ofstream(base, std::ios::binary) << "user_language = 2\nuser_country = 53 # Japan\n";
    Check(ReadGameLanguage(base, user) == 9, "languages: fm4.toml's pair (Japanese)");
    std::ofstream(user, std::ios::binary) << "# hand\r\nfm4_fov_hood = 75\r\nuser_country = 31\r\nuser_language=5\r\n";
    Check(ReadGameLanguage(base, user) == 15, "languages: fm4.user.toml wins (Spanish (Spain), CRLF, no spaces)");
    std::string err;
    Check(SetGameLanguage(user, 1, &err) && ReadGameLanguage(base, user, &l, &c) == 1 && l == 1 && c == 23,
          "languages: Czech written " + err);
    std::ifstream t(user, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
    t.close();
    Check(text.find("fm4_fov_hood = 75") != std::string::npos && text.find("# hand") != std::string::npos &&
              text.find("user_language = 1\n") != std::string::npos && text.find("user_country = 23\n") != std::string::npos &&
              text.find("user_language=5") == std::string::npos,
          "languages: other lines kept, the pair replaced in place");
    std::ofstream(user, std::ios::binary | std::ios::trunc) << "user_language = 10\n";
    Check(ReadGameLanguage(base, user, &l, &c) == -1 && l == 10 && c == 53, "languages: a pair set by hand is none of them");
    Check(!SetGameLanguage(user, kGameLanguageCount, &err), "languages: no 17th entry");
    fs::remove_all(dir, ec);
  }

  // The player's music folder: written into fm4.user.toml as a TOML string the game reads back, with any
  // characters a path holds; empty = the system's Music folder; the songs counted as the game finds them.
  {
    const fs::path dir = scratch / "music folder";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path base = dir / "fm4.toml", user = dir / "fm4.user.toml";
    Check(ReadMusicFolder(base, user).empty(), "music folder: none set, the system's Music folder");
    std::ofstream(base, std::ios::binary) << "fm4_custom_music_folder = 'D:\\Music' # literal\n";
    Check(ReadMusicFolder(base, user) == "D:\\Music", "music folder: fm4.toml's, a literal string");
    std::ofstream(user, std::ios::binary) << "# hand\r\nfm4_fov_hood = 75\r\n";
    std::string err;
    const std::string odd = "E:\\M\xC3\xBCsic \"Live\"\\Caf\xC3\xA9's #1";  // backslashes, quotes, UTF-8, ' and #
    Check(SetMusicFolder(user, odd, &err) && ReadMusicFolder(base, user) == odd, "music folder: written and read back " + err);
    {
      std::ifstream t(user, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
      Check(text.find("fm4_fov_hood = 75") != std::string::npos && text.find("# hand") != std::string::npos &&
                text.find("fm4_custom_music_folder = \"E:\\\\M\xC3\xBCsic \\\"Live\\\"\\\\Caf\xC3\xA9's #1\"") != std::string::npos,
            "music folder: a TOML basic string, other lines kept");
    }
    Check(SetMusicFolder(user, "", &err) && ReadMusicFolder(base, user).empty(),
          "music folder: cleared back to the system's Music folder (over fm4.toml's)");
    std::string parsed;
    Check(ParseTomlString(" \"a\\u00e9\\tb\" # c", &parsed) && parsed == "a\xC3\xA9\tb" && !ParseTomlString("12", &parsed) &&
              !ParseTomlString("\"open", &parsed),
          "music folder: TOML string escapes, a number and an open string refused");
    const fs::path songs = dir / "songs";
    fs::create_directories(songs / "Album" / "Disc 2", ec);
    for (const char* name : {"a.mp3", "b.FLAC", "c.ogg", "Album/d.wav", "Album/Disc 2/e.oga", "notes.txt", "cover.jpg",
                             "f.m4a"}) {
      std::ofstream(songs / name, std::ios::binary) << "x";
    }
    const SongCount count = CountSongs(songs);
    Check(count.exists && count.songs == 5 && !count.more, "music folder: 5 songs in folders, other files left out");
    Check(CountSongs(songs, nullptr, 3).more && !CountSongs(dir / "no such folder").exists,
          "music folder: a count stops at its limit; a missing folder");
    Check(!SystemMusicFolder().empty(), "music folder: the system's Music folder is known");
    fs::remove_all(dir, ec);
  }
  // Lights from the test profile.
  if (fs::exists(test_user, ec)) {
    Layout layout;
    layout.paths.user = test_user;
    layout.paths.game = repo / "data" / "extracted" / "disc1";
    layout.paths.update = repo / "data" / "update" / "tu00000008" / "disc001";
    ScanResult scan;
    ScanPaths({repo / "data" / "dlc"}, inv, scan, nullptr, {});
    ContentState st = ComputeState(inv, layout, scan);
    std::printf("      data\\user-test: FM4 %d of %d installed, %d found; ports %d of %d installed, %d waiting, %d off\n",
                st.fm4_installed, st.fm4_total, st.fm4_found, st.ports_installed, st.ports_default,
                st.ports_waiting, st.ports_off);
    Check(st.fm4_total == 23, "FM4 rows: 23");
    const size_t seen = st.installed_port_media.size();
    Check(seen > 100, "ported cars seen in the store: " + std::to_string(seen));
    int unmatched = 0;
    for (const std::string& m : st.installed_port_media) {
      bool known = false;
      for (const InventoryPort& p : inv.ports) {
        std::string lower = p.media;
        for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        known |= lower == m;
      }
      if (!known && unmatched++ < 5) std::printf("      not in the inventory: %s\n", m.c_str());
    }
    std::printf("      %d installed ported cars not in the inventory\n", unmatched);
    for (const InventoryPort& p : inv.ports) {
      std::string lower = p.media;
      for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
      if (p.install_default && !st.installed_port_media.count(lower)) {
        std::printf("      not installed in data\\user-test: %s (%s)\n", p.name.c_str(), p.media.c_str());
      }
    }
    int matched = 0;
    for (const FoundFile& f : scan.files) matched += f.kind == FoundKind::kKnownPackage;
    Check(matched == 16, "data\\dlc: " + std::to_string(matched) + " of 16 packs recognised");
  }

  // Zips, made here in the scratch folder from the project's own files: a deflated
  // title update, a stored download in a Zip64 zip, made-up disc images (read through, and known by
  // their CRC-32), a save, a method setup can't read and a damaged entry.
  if (fs::exists(hyundai, ec) && fs::exists(tu_pkg, ec) && fs::exists(test_user, ec)) {
    const fs::path zdir = scratch / "zips";
    fs::remove_all(zdir, ec);
    fs::create_directories(zdir, ec);
    const std::vector<uint8_t> hy = ReadAll(hyundai);
    const std::string hy_name = "CB942450EAE9FBC51E3D67B63B7D5F5C35ED973E4D";
    Layout layout;
    layout.paths.user = scratch / "zuser";
    layout.paths.game = scratch / "zgame";
    layout.paths.update = scratch / "zupdate";
    for (const fs::path& p : {layout.paths.user, layout.paths.game, layout.paths.update}) fs::remove_all(p, ec);
    fs::create_directories(layout.paths.game, ec);
    const fs::path game_pack = test_user / "0000000000000000" / "4D530910" / "00000002" / hy_name;
    auto install = [&](const ScanResult& scan, const std::string& id, const Inventory& with) {
      ContentState st = ComputeState(with, layout, scan);
      std::vector<InstallItem> picked;
      for (const InstallItem& item : PlanInstall(st)) {
        if (item.source_id == id) picked.push_back(item);
      }
      std::string e;
      if (picked.empty() || !PrepareInstall(picked, &e)) return "not planned " + e;
      std::atomic<bool> cancel{false};
      InstallOutcome out = InstallPackages(picked, layout, cancel, {});
      return out.status == InstallStatus::kDone ? std::string() : out.error;
    };
    auto found = [](const ScanResult& scan, const std::string& id) -> const FoundFile* { return scan.ForSource(id); };

    // The title update, deflated.
    const fs::path tu_zip = zdir / "update.zip";
    Check(WriteZip(tu_zip, {{"Title Update/tu00000008_00000000", ReadAll(tu_pkg), 8}}, false), "zip: write update.zip");
    ScanResult s1;
    ScanPaths({tu_zip}, inv, s1, nullptr, {});
    const FoundFile* tu = found(s1, "fm4.tu8");
    Check(tu && tu->kind == FoundKind::kTitleUpdate && tu->member == "Title Update/tu00000008_00000000",
          "zip: the title update found inside update.zip");
    std::string why = install(s1, "fm4.tu8", inv);
    Check(why.empty() && SameTree(layout.paths.update, repo / "data" / "update" / "tu00000008" / "disc001", &why),
          "zip: title update installed from the zip, files as data\\update\\tu00000008\\disc001 " + why);

    // A download, stored, in a Zip64 zip (as tools write zips over 4 GB).
    const fs::path dl_zip = zdir / "download.zip";
    Check(WriteZip(dl_zip, {{"4D530910/00000002/" + hy_name, hy, 0}}, true), "zip: write download.zip (Zip64)");
    std::vector<ZipEntry> entries;
    Check(ReadZipDirectory(dl_zip, entries, &err) && entries.size() == 1 && entries[0].size == hy.size() &&
              entries[0].method == 0,
          "zip: Zip64 central directory read " + err);
    ScanResult s2;
    ScanPaths({dl_zip}, inv, s2, nullptr, {});
    Check(found(s2, "fm4.pack.28") != nullptr, "zip: the Hyundai pack found inside download.zip");
    why = install(s2, "fm4.pack.28", inv);
    Check(why.empty() && SameTree(ContentStore(layout) / "00000002" / hy_name, game_pack, &why),
          "zip: pack installed from the zip as the game installed it " + why);
    Check(!fs::exists(layout.paths.user / "fm4_setup_staging", ec), "zip: no staging left");
    fs::remove_all(layout.paths.user, ec);

    // A made-up Disc 2 with the pack inside, deflated in a Zip64 zip: read through (no CRC known).
    const std::vector<uint8_t> image2 =
        MakeXiso({{"default.xex", FakeXex(0x0F5C87F9, 2, 2)}, {"content/0000000000000000/4d530910/00000002/" + hy_name, hy}});
    const fs::path img_zip = zdir / "disc2.zip";
    Check(WriteZip(img_zip, {{"Disc 2.iso", image2, 8}}, true), "zip: write disc2.zip (a " +
                                                                    std::to_string(image2.size() >> 20) + " MB image)");
    ScanResult s3;
    ScanPaths({img_zip}, inv, s3, nullptr, {});
    const FoundFile* in_img = found(s3, "fm4.pack.28");
    Check(in_img && in_img->in_image && in_img->offset > 0 && in_img->member == "Disc 2.iso",
          "zip: the pack found inside the zipped image (read through)");
    why = install(s3, "fm4.pack.28", inv);
    Check(why.empty() && SameTree(ContentStore(layout) / "00000002" / hy_name, game_pack, &why),
          "zip: pack installed from inside the zipped image " + why);
    fs::remove_all(layout.paths.user, ec);
    // The same image known by its CRC-32 (as the inventory knows FM4's and FM3's): no reading at the
    // scan; the pack is looked up by name when it installs.
    Inventory known = inv;
    for (InventorySource& s : known.sources) {
      if (s.id == "fm4.disc2") {
        s.crc32 = uint32_t(mz_crc32(MZ_CRC32_INIT, image2.data(), image2.size()));
        s.size = image2.size();
      }
      if (s.id == "fm4.pack.28") s.provided_by = "fm4.disc2";
    }
    ScanResult s4;
    ScanPaths({img_zip}, known, s4, nullptr, {});
    const FoundFile* by_crc = found(s4, "fm4.pack.28");
    Check(found(s4, "fm4.disc2") && by_crc && by_crc->in_image && by_crc->offset == 0,
          "zip: the image known by its CRC-32, its packs listed");
    why = install(s4, "fm4.pack.28", known);
    Check(why.empty() && SameTree(ContentStore(layout) / "00000002" / hy_name, game_pack, &why),
          "zip: pack installed from the CRC-known image, found by name " + why);
    fs::remove_all(layout.paths.user, ec);
    // Another edition's copy of a pack in a CRC-known image (same_as, as FM3's Ultimate Collection Disc 2):
    // named after the original with the copy's size, so both the original's row and the copy are found,
    // as when the image itself is read (the zipped image once left the original's row
    // "not provided").
    {
      Inventory copy_inv = known;
      for (InventorySource& s : copy_inv.sources) {
        if (s.id == "fm4.pack.28") s.provided_by.clear();
      }
      InventorySource copy = *copy_inv.Find("fm4.pack.28");
      copy.id = "fm4.pack.28.copy";
      copy.same_as = "fm4.pack.28";
      copy.provided_by = "fm4.disc2";
      copy.size += 4096;
      copy_inv.sources.push_back(copy);
      ScanResult s6;
      ScanPaths({img_zip}, copy_inv, s6, nullptr, {});
      const FoundFile* as_original = found(s6, "fm4.pack.28");
      const ContentState cs = ComputeState(copy_inv, layout, s6);
      const SourceState* orig_row = cs.Find("fm4.pack.28");
      const SourceState* copy_row = cs.Find("fm4.pack.28.copy");
      Check(as_original && as_original->size == copy.size && !found(s6, "fm4.pack.28.copy") && orig_row &&
                !orig_row->found.empty() && copy_row && !copy_row->found.empty(),
            "zip: another edition's copy in a CRC-known image is found as the original and as the copy");
    }

    // A made-up Disc 1: found by its default.xex; refused by the real Disc 1's SHA-1; installed with
    // its own (one pass: copy and check).
    const std::vector<uint8_t> image1 = MakeXiso({{"default.xex", FakeXex(0x26FF1101, 1, 2)},
                                                  {"media/readme.txt", std::vector<uint8_t>(70000, 'm')}});
    const fs::path d1_zip = zdir / "disc1.zip";
    Check(WriteZip(d1_zip, {{"FM4/Disc 1.iso", image1, 8}}, false), "zip: write disc1.zip");
    ScanResult s5;
    ScanPaths({d1_zip}, inv, s5, nullptr, {});
    const FoundFile* d1 = found(s5, "fm4.disc1");
    Check(d1 && d1->member == "FM4/Disc 1.iso", "zip: Disc 1 found inside disc1.zip (its default.xex)");
    InstallItem disc;
    disc.kind = InstallItem::Kind::kDisc1;
    disc.package = d1_zip;
    disc.member = "FM4/Disc 1.iso";
    disc.sha1 = inv.Find("fm4.disc1")->sha1;
    std::string derr;
    const bool refused1 = !InstallDisc1(disc, layout, [](uint64_t, const char*) {}, &derr) &&
                          derr.find("SHA-1") != std::string::npos && !fs::exists(layout.paths.game / "default.xex", ec);
    Check(refused1, "zip: a Disc 1 that isn't the NTSC-U one is refused, nothing left: " + derr.substr(0, 50));
    disc.sha1 = ToHex(Sha1::Of(image1.data(), image1.size()));
    derr.clear();
    Check(InstallDisc1(disc, layout, [](uint64_t, const char*) {}, &derr) &&
              ReadAll(layout.paths.game / "default.xex") == FakeXex(0x26FF1101, 1, 2) &&
              fs::file_size(layout.paths.game / "media" / "readme.txt", ec) == 70000,
          "zip: Disc 1 installed from the zip in one pass " + derr);
    // Another dump of the same disc (Redump's differs only outside the file system): an
    // image with an unknown SHA-1 passes when every game file matches the disc's list, zipped or plain;
    // one file different is refused, named.
    {
      InventorySource made;
      made.files = {{"default.xex", FakeXex(0x26FF1101, 1, 2).size(),
                     ToHex(Sha1::Of(FakeXex(0x26FF1101, 1, 2).data(), FakeXex(0x26FF1101, 1, 2).size()))},
                    {"media/readme.txt", 70000, ToHex(Sha1::Of(std::vector<uint8_t>(70000, 'm').data(), 70000))}};
      disc.src = &made;
      disc.sha1 = std::string(40, '1');  // not this image's
      fs::remove_all(layout.paths.game, ec);
      derr.clear();
      const bool zipped_ok = InstallDisc1(disc, layout, [](uint64_t, const char*) {}, &derr) &&
                             fs::file_size(layout.paths.game / "media" / "readme.txt", ec) == 70000;
      const fs::path plain = zdir / "dump.iso";
      std::ofstream(plain, std::ios::binary).write(reinterpret_cast<const char*>(image1.data()), std::streamsize(image1.size()));
      InstallItem p = disc;
      p.package = plain;
      p.member.clear();
      fs::remove_all(layout.paths.game, ec);
      const bool plain_ok = InstallDisc1(p, layout, [](uint64_t, const char*) {}, &derr);
      made.files[1].sha1 = std::string(40, 'a');  // the disc's readme isn't this one
      fs::remove_all(layout.paths.game, ec);
      PackFolderCheck c;
      const bool plain_refused = !InstallDisc1(p, layout, [](uint64_t, const char*) {}, &derr, &c) &&
                                 c.different.size() == 1 && c.different[0] == "media/readme.txt" &&
                                 !fs::exists(layout.paths.game / "default.xex", ec);
      Check(zipped_ok && plain_ok && plain_refused,
            "a disc image of unknown SHA-1: passes by its files (zipped and plain), refused with the file named");
      disc.src = nullptr;
      fs::remove(plain, ec);
    }

    // A save, a method setup can't read, a damaged entry.
    const fs::path save = repo / "Original FM4 save" / "4D530910" / "00000001" / "ForzaProfile";
    if (fs::exists(save, ec)) {
      const fs::path save_zip = zdir / "save.zip";
      WriteZip(save_zip, {{"ForzaProfile", ReadAll(save), 8}}, false);
      ScanResult s6;
      ScanPaths({save_zip}, inv, s6, nullptr, {});
      Check(s6.files.size() == 1 && s6.files[0].kind == FoundKind::kSave && s6.files[0].member == "ForzaProfile",
            "zip: a 360 save found inside save.zip");
    }
    const fs::path odd_zip = zdir / "odd.zip";
    WriteZip(odd_zip, {{"Disc.iso", image1, 14}}, false);
    ScanResult s7;
    ScanPaths({odd_zip}, inv, s7, nullptr, {});
    Check(s7.files.size() == 1 && s7.files[0].note.find("(LZMA)") != std::string::npos,
          "zip: an LZMA entry is named, not read: " + (s7.files.empty() ? std::string() : s7.files[0].note));
    std::vector<uint8_t> bad = ReadAll(tu_zip);
    bad[bad.size() / 2] ^= 0x55;
    const fs::path bad_zip = zdir / "damaged.zip";
    std::ofstream(bad_zip, std::ios::binary).write(reinterpret_cast<const char*>(bad.data()), std::streamsize(bad.size()));
    std::vector<ZipEntry> be;
    std::string berr;
    const bool caught = ReadZipDirectory(bad_zip, be, &berr) && !be.empty() &&
                        !UnzipEntryTo(bad_zip, be[0], zdir / "damaged.out", nullptr, {}, &berr) &&
                        !fs::exists(zdir / "damaged.out", ec);
    Check(caught, "zip: a damaged entry is caught (" + berr.substr(0, 70) + ")");
    for (const fs::path& p : {layout.paths.user, layout.paths.game, layout.paths.update, zdir}) fs::remove_all(p, ec);
  } else {
    std::printf("skip  zips: data\\dlc, Game Files\\tu00000008_00000000 or data\\user-test not here\n");
  }

  // The uninstaller, on two made-up installs in the scratch folder (normal: with a scratch
  // %LOCALAPPDATA%, never the real one; portable: saves copied out first).
  {
    const fs::path base = scratch / "uninstall";
    fs::remove_all(base, ec);
    const fs::path local = base / "localappdata";
#ifdef _WIN32
    _wputenv_s(L"LOCALAPPDATA", local.c_str());
#else
    setenv("XDG_DATA_HOME", PathToUtf8(local).c_str(), 1);
#endif
    auto put = [](const fs::path& p, const std::string& text) {
      std::error_code e;
      fs::create_directories(p.parent_path(), e);
      std::ofstream(p, std::ios::binary) << text;
    };
    auto make_install = [&](const fs::path& dir, const fs::path& data) {
      for (const char* f : {"FM4ever.exe", "FM4ever-Setup.exe", "rexruntime.dll", "inventory.json", "fm4.toml",
                            "THIRD-PARTY-NOTICES.txt"}) {
        put(dir / f, std::string(1000, 'x'));
      }
      put(dir / "fm4.user.toml", "user_xuid = \"E000123456789ABC\"\nuser_gamertag = \"Tester\"\n");
      put(dir / "game" / "default.xex", std::string(5000, 'g'));
      put(dir / "update" / "default.xexp", std::string(300, 'u'));
      put(dir / "screenshots" / "FM4 1.png", std::string(200, 's'));
      put(dir / "my", "not FM4ever's");
      put(dir / "benchmark" / "amalfi-stock" / "DatabaseReservedName4001", std::string(60, 'r'));
      put(dir / "benchmarks" / "history.csv", std::string(40, 'h'));
      put(data / "user" / "0000000000000000" / "4D530910" / "00000002" / "pack" / "a", std::string(7000, 'p'));
      // a ported FM3 track (installed with the packs) and its build's log
      put(data / "user" / "0000000000000000" / "4D530910" / "00000002" / "4d53091054001006" / "Media" / "DLCZips" /
              "4102_pri_65.zip",
          std::string(500, 't'));
      put(data / "user" / "fm4_tracks.log", std::string(20, 'l'));
      // the record of the converted packs' revisions: it goes with them
      put(data / "user" / "fm4_ports.json", std::string(25, 'r'));
      // the ported cars' paint names and names cache: made from them, they go with them
      put(data / "user" / "fm4_port_paints.tsv", std::string(15, 'n'));
      put(data / "user" / "fm4_ported_names.json", std::string(12, 'c'));
      put(data / "user" / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile" / "a", std::string(900, 'c'));
      put(data / "user" / "fm4_installed" / "pack", "");
      put(data / "user" / "fm4_setup.txt", "text_size=large\n");
      put(data / "user" / "achievements" / "4D530910.toml", std::string(50, 'a'));
      put(data / "screenshots" / "FM4 2.png", std::string(30, 's'));
      put(data / "backups" / "auto-20261016-211033" / "E000123456789ABC" / "a", std::string(300, 'b'));
      put(data / "cache" / "shaders" / "x", std::string(400, 'h'));
      put(data / "logs" / "fm4_001.log", "log");
      put(dir / "python" / "python.exe", std::string(100, 'y'));  // the car converter
      put(dir / "convert" / "scripts" / "data" / "hzbatch.py", std::string(100, 'z'));
      put(dir / "art" / "wide_title.png", std::string(70, 'w'));  // the shipped wide art (fm4_wide_art_dir)
    };
    // Normal.
    const fs::path normal = base / "FM4ever";
    make_install(normal, local / "FM4ever");
    // An unfinished car conversion: its folder links to the installed game; the uninstall removes the
    // link, never what it points at (a folder outside here stands in for the game).
    const fs::path outside = base / "outside game";
    put(outside / "default.xex", std::string(1000, 'o'));
    put(local / "FM4ever" / "user" / "fm4_convert" / "sources.json", std::string(10, 'j'));
    bool linked = false;
#ifdef _WIN32
    {
      const fs::path link = local / "FM4ever" / "user" / "fm4_convert" / "data" / "extracted" / "disc1";
      fs::create_directories(link.parent_path(), ec);
      const std::string cmd = "cmd /c mklink /J \"" + PathToUtf8(link) + "\" \"" + PathToUtf8(outside) + "\" >nul";
      linked = std::system(cmd.c_str()) == 0 && fs::exists(link / "default.xex", ec);
      Check(linked, "a junction for the conversion test");
      // setup's own clean-up after converting (SetupApp::RunConversion): the link removed, then the folder;
      // and remove_all alone never follows it either
      const fs::path conv = base / "fm4_convert";
      const std::string mk = "cmd /c mklink /J \"" + PathToUtf8(conv / "disc1") + "\" \"" + PathToUtf8(outside) + "\" >nul";
      fs::create_directories(conv, ec);
      std::system(mk.c_str());
      fs::remove(conv / "disc1", ec);
      const bool unlinked = !fs::exists(conv / "disc1", ec) && fs::exists(outside / "default.xex", ec);
      std::system(mk.c_str());
      fs::remove_all(conv, ec);
      Check(unlinked && !fs::exists(conv, ec) && fs::exists(outside / "default.xex", ec),
            "conversion clean-up: the link to the game goes, the game stays");
    }
#endif
    Layout nl = ResolveLayout(normal);
    // The arcade folder setup makes (CreateArcadeFolder): empty, in the program folder; not again; not when the cars'
    // list wasn't read, nor while an arcade car is installed (an empty folder would remove it).
    {
      const std::vector<ArcadeCar> none;
      std::vector<ArcadeCar> one(1);
      one[0].package = "4d530910480000aa";
      one[0].rom = "scud";
      std::string note;
      Check(!CreateArcadeFolder(nl, nullptr, &note) && !fs::exists(normal / "arcade", ec) && !note.empty(),
            "arcade folder: not made when the cars' list wasn't read");
      put(ContentStore(nl) / "00000002" / "4d530910480000aa" / "x", "car");
      put(ContentStore(nl) / "Headers" / "00000002" / "4d530910480000aa.header", "h");
      Check(!CreateArcadeFolder(nl, &one, &note) && !fs::exists(normal / "arcade", ec) &&
                note.find("installed without it") != std::string::npos,
            "arcade folder: not made while an arcade car is installed without it");
      fs::remove_all(ContentStore(nl) / "00000002" / "4d530910480000aa", ec);
      fs::remove(ContentStore(nl) / "Headers" / "00000002" / "4d530910480000aa.header", ec);
      Check(CreateArcadeFolder(nl, &one, &note) && fs::is_directory(normal / "arcade", ec) && fs::is_empty(normal / "arcade", ec) &&
                note.find("made the folder") != std::string::npos,
            "arcade folder: made, empty, in the program folder");
      Check(!CreateArcadeFolder(nl, &none, &note) && note.empty(), "arcade folder: already there, nothing done");
      const ArcadeScan as = ScanArcadeFolder(ArcadeFolder(nl));
      const ArcadePlan ap = PlanArcade(one, as, nl, {}, nullptr);
      Check(as.folder && as.sets.empty() && ap.jobs.empty() && ap.remove.empty() && ap.log.empty(),
            "arcade folder: empty, the arcade step finds nothing and does nothing");
    }
    UninstallPlan np = PlanUninstall(nl);
    Check(np.refused.empty() && !np.portable && np.data_root == local / "FM4ever", "uninstall plan: a normal install");
    Check(np.others.size() == 1 && np.others[0].filename() == "my", "uninstall plan: other files are left");
    Check(np.saves.size() == 6 && np.saves[0].what == "Profile Tester" && np.saves_bytes == 900 + 50 + 300 + 200 + 30 + 40,
          "uninstall plan: the saves (profile Tester, achievements, save backups, screenshots, benchmark results)");
    Check(np.remove_bytes == 6000 + 5000 + 300 + 7000 + 500 + 20 + 25 + 15 + 12 + 16 + 400 + 3 + 200 + 10 + 60 + 70 +
                                 (fs::file_size(normal / "fm4.user.toml", ec)),
          "uninstall plan: what goes (the converter and the art with the programs, a link not followed), " +
              std::to_string(np.remove_bytes) + " bytes");
    Check(std::any_of(np.remove.begin(), np.remove.end(), [](const UninstallPart& p) {
            return p.path.filename() == "fm4_ports.json" && p.what == "Installed optional content";
          }),
          "uninstall plan: the record of the converted packs' revisions goes with the installed packs");
    for (const char* f : {"fm4_port_paints.tsv", "fm4_ported_names.json"}) {
      Check(std::any_of(np.remove.begin(), np.remove.end(), [&](const UninstallPart& p) {
              return p.path.filename() == f && p.what == "Installed optional content";
            }),
            std::string("uninstall plan: ") + f + " (made from the ported cars) goes with the installed packs");
    }
    UninstallResult nr = RunUninstall(np, SavesChoice::kKeep, {}, normal / "FM4ever-Setup.exe", {});
    Check(nr.ok && nr.left.empty() && nr.deferred.empty(), "uninstall (normal, saves kept): nothing left over");
    Check(!fs::exists(normal / "game", ec) && !fs::exists(normal / "FM4ever.exe", ec) &&
              !fs::exists(local / "FM4ever" / "user" / "0000000000000000", ec) &&
              !fs::exists(local / "FM4ever" / "cache", ec) && !fs::exists(local / "FM4ever" / "user" / "fm4_setup.txt", ec) &&
              !fs::exists(normal / "benchmark", ec) && !fs::exists(local / "FM4ever" / "user" / "fm4_tracks.log", ec) &&
              !fs::exists(local / "FM4ever" / "user" / "fm4_ports.json", ec) &&
              !fs::exists(local / "FM4ever" / "user" / "fm4_port_paints.tsv", ec) &&
              !fs::exists(local / "FM4ever" / "user" / "fm4_ported_names.json", ec),
          "uninstall (normal): game, packs (a ported track's too) and their revisions, cache, setup's notes and logs, the benchmark replay gone");
    Check(fs::exists(local / "FM4ever" / "user" / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile" / "a", ec) &&
              fs::exists(normal / "screenshots" / "FM4 1.png", ec) && fs::exists(normal / "my", ec) &&
              fs::exists(local / "FM4ever" / "user" / "achievements" / "4D530910.toml", ec) &&
              fs::exists(local / "FM4ever" / "backups" / "auto-20261016-211033" / "E000123456789ABC" / "a", ec) &&
              fs::exists(normal / "benchmarks" / "history.csv", ec) && fs::exists(local / "FM4ever" / "screenshots" / "FM4 2.png", ec),
          "uninstall (normal): the saves, achievements, save backups, screenshots, benchmark results and other files stay");
    Check(!fs::exists(normal / "python", ec) && !fs::exists(normal / "convert", ec) &&
              !fs::exists(normal / "art", ec) && !fs::exists(local / "FM4ever" / "user" / "fm4_convert", ec),
          "uninstall (normal): the converter, the shipped art and an unfinished conversion gone");
    Check(!fs::exists(normal / "arcade", ec), "uninstall (normal): the empty arcade folder setup made is gone, not named as left");
    {
      // the arcade folder with the player's ROM zips in it: left and named, the zips untouched
      const fs::path roms = base / "FM4ever arcade";
      make_install(roms, roms);
      put(roms / "portable.txt", "portable");
      std::error_code e3;
      fs::remove(roms / "my", e3);
      put(roms / "arcade" / "scud.zip", std::string(64, 'r'));
      UninstallPlan rp = PlanUninstall(ResolveLayout(roms));
      Check(rp.others.size() == 1 && rp.others[0].filename() == "arcade", "uninstall plan: an arcade folder with ROM zips is left");
      UninstallResult rr = RunUninstall(rp, SavesChoice::kCopyOut, base / "arcade saves copy", roms / "FM4ever-Setup.exe", {});
      Check(rr.ok && fs::is_regular_file(roms / "arcade" / "scud.zip", e3) && fs::file_size(roms / "arcade" / "scud.zip", e3) == 64,
            "uninstall: the ROM zips in the arcade folder stay");
    }
    if (linked) Check(fs::exists(outside / "default.xex", ec), "uninstall: what a link points at stays");
    // Portable, saves copied out.
    const fs::path port = base / "FM4ever portable";
    make_install(port, port);
    put(port / "portable.txt", "portable");
    std::error_code e2;
    fs::remove(port / "my", e2);
    UninstallPlan pp = PlanUninstall(ResolveLayout(port));
    Check(pp.refused.empty() && pp.portable && pp.others.empty() && pp.saves.size() == 5,
          "uninstall plan: a portable install (backups\\ is the game's, not left as someone else's)");
    const fs::path copy = base / "saves copy";
    UninstallResult pr = RunUninstall(pp, SavesChoice::kCopyOut, copy, port / "FM4ever-Setup.exe", {});
    Check(pr.ok && pr.left.empty() && pr.saves_copied_to == copy, "uninstall (portable, saves copied out)");
    Check(fs::exists(copy / "user" / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile" / "a", ec) &&
              fs::exists(copy / "screenshots" / "FM4 1.png", ec) && fs::exists(copy / "fm4.user.toml", ec) &&
              fs::exists(copy / "user" / "achievements" / "4D530910.toml", ec) &&
              fs::exists(copy / "backups" / "auto-20261016-211033" / "E000123456789ABC" / "a", ec),
          "uninstall (portable): the copy holds the profile, achievements, save backups, screenshots, fm4.user.toml");
    Check(!fs::exists(port, ec), "uninstall (portable): the folder is gone");
    // Normal, saves copied out: the data folder's layout in the copy (user\, backups\, screenshots\), what lies beside
    // the program under "Program folder\"; nothing outside the copy; the saves removed only after that.
    {
      fs::remove_all(local / "FM4ever", ec);
      const fs::path normal2 = base / "FM4ever normal";
      make_install(normal2, local / "FM4ever");
      UninstallPlan np2 = PlanUninstall(ResolveLayout(normal2));
      Check(np2.refused.empty() && !np2.portable && np2.saves.size() == 6, "uninstall plan: a normal install to copy out");
      UninstallResult inside = RunUninstall(np2, SavesChoice::kCopyOut, local / "FM4ever" / "copy", normal2 / "FM4ever-Setup.exe", {});
      UninstallResult inside2 = RunUninstall(np2, SavesChoice::kCopyOut, normal2 / "copy", normal2 / "FM4ever-Setup.exe", {});
      Check(!inside.ok && !inside2.ok && fs::exists(normal2 / "FM4ever.exe", ec) &&
                fs::exists(local / "FM4ever" / "user" / "E000123456789ABC" / "4D530910" / "00000001" / "ForzaProfile" / "a", ec),
            "uninstall (normal): a copy into the folders that go is refused, nothing removed");
      const fs::path copy2 = base / "normal saves copy";
      UninstallResult nr2 = RunUninstall(np2, SavesChoice::kCopyOut, copy2, normal2 / "FM4ever-Setup.exe", {});
      Check(nr2.ok && nr2.left.empty() && nr2.saves_copied_to == copy2, "uninstall (normal, saves copied out): " + nr2.error + nr2.detail);
      std::set<std::string> copied;
      for (fs::recursive_directory_iterator it(copy2, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        const std::u8string g = it->path().lexically_relative(copy2).generic_u8string();
        copied.insert(std::string(g.begin(), g.end()));
      }
      const std::set<std::string> want = {"user/E000123456789ABC/4D530910/00000001/ForzaProfile/a",
                                          "user/achievements/4D530910.toml",
                                          "backups/auto-20261016-211033/E000123456789ABC/a",
                                          "screenshots/FM4 2.png",
                                          "Program folder/screenshots/FM4 1.png",
                                          "Program folder/benchmarks/history.csv",
                                          "fm4.user.toml"};
      std::string got;
      for (const std::string& c : copied) got += (got.empty() ? "" : ", ") + c;
      Check(copied == want, "uninstall (normal): the copy holds every save, in the data folder's layout (" + got + ")");
      Check(!fs::exists(base / "Users", ec) && !fs::exists(base / "localappdata" / "FM4ever" / "user" / "E000123456789ABC", ec) &&
                !fs::exists(normal2 / "screenshots", ec) && !fs::exists(local / "FM4ever" / "backups", ec),
            "uninstall (normal): nothing copied outside the copy; the saves removed after it");
      // Where each part goes, on another drive too (the copy never takes a path from one folder to the other).
      UninstallPlan crossed;
#ifdef _WIN32
      crossed.exe_dir = fs::path(L"D:\\Games\\FM4ever");
      crossed.data_root = fs::path(L"C:\\Users\\P\\AppData\\Local\\FM4ever");
      const fs::path elsewhere = fs::path(L"E:\\Saves");
#else
      crossed.exe_dir = fs::path("/mnt/games/FM4ever");
      crossed.data_root = fs::path("/home/p/.local/share/FM4ever");
      const fs::path elsewhere = fs::path("/srv/saves");
#endif
      Check(SavesCopyPath(crossed, crossed.data_root / "user" / "E000123456789ABC") == fs::path("user") / "E000123456789ABC" &&
                SavesCopyPath(crossed, crossed.exe_dir / "screenshots") == fs::path("Program folder") / "screenshots" &&
                SavesCopyPath(crossed, elsewhere).empty() && SavesCopyPath(crossed, crossed.data_root).empty(),
            "uninstall: each part of the saves goes below its own folder's name, on any drive");
      crossed.portable = true;
      crossed.data_root = crossed.exe_dir;
      Check(SavesCopyPath(crossed, crossed.exe_dir / "user" / "achievements") == fs::path("user") / "achievements",
            "uninstall: a portable install's copy keeps its folder's layout");
    }
    // Refused for a development setup.
    const fs::path dev = base / "dev";
    put(dev / "fm4.toml", "game_data_root = \"C:/somewhere/disc1\"\n");
    Check(!PlanUninstall(ResolveLayout(dev)).refused.empty(), "uninstall: refused for a development setup");
    // What a release and its update leave in the folder: the licence, the release's list and its
    // signature, a file renamed aside, the staging folder. All FM4ever's; a look-alike name is not.
    {
      const fs::path up = base / "FM4ever updated";
      put(up / "FM4ever.exe", "x");
      put(up / "portable.txt", "portable");
      put(up / "LICENSE.md", "licence");
      put(up / "release.json", "{}");
      put(up / "release.json.sig", "00");
      put(up / "gamecode.stamp", "fm4ever_version=0.4.12\n");
      put(up / "bin" / "rexgpu-xenos.dll", "x");
      put(up / "bin" / "fm4_game.dll", "x");
      put(up / "bin" / "gamecode.stamp", "fm4ever_version=0.4.13\n");
      put(up / "FM4ever-Setup.exe.fm4old", "old");
      put(up / "rexruntime.dll.FM4OLD", "old");
      put(up / ".fm4update" / "journal.json", "{}");
      put(up / ".fm4update" / "staging" / "FM4ever.exe", "new");
      put(up / "notes.fm4old.txt", "not FM4ever's");
      put(up / "fm4update" / "mine.txt", "not FM4ever's");
      UninstallPlan upp = PlanUninstall(ResolveLayout(up));
      Check(upp.refused.empty() && upp.portable, "uninstall plan after an update: a portable install");
      auto others = upp.others;
      std::sort(others.begin(), others.end());
      Check(others.size() == 2 && others[0].filename() == "fm4update" && others[1].filename() == "notes.fm4old.txt",
            "uninstall plan after an update: LICENSE.md, release.json(.sig), .fm4old and .fm4update\\ are FM4ever's, " +
                std::to_string(others.size()) + " others");
      UninstallResult upr = RunUninstall(upp, SavesChoice::kKeep, {}, up / "FM4ever-Setup.exe", {});
      Check(upr.ok && upr.left.empty() && upr.deferred.empty(), "uninstall after an update: nothing left over");
      Check(!fs::exists(up / "LICENSE.md", ec) && !fs::exists(up / "release.json", ec) &&
                !fs::exists(up / "release.json.sig", ec) && !fs::exists(up / "FM4ever-Setup.exe.fm4old", ec) &&
                !fs::exists(up / "rexruntime.dll.FM4OLD", ec) && !fs::exists(up / ".fm4update", ec) && !fs::exists(up / "bin", ec),
            "uninstall after an update: the licence, the list, the old files, bin\\ and the staging folder are gone");
      Check(fs::exists(up / "notes.fm4old.txt", ec) && fs::exists(up / "fm4update" / "mine.txt", ec),
            "uninstall after an update: the player's look-alike files stay");
    }
    // The hand-off after exit: a file deleted by the hidden cmd.exe, then its empty folder.
    put(base / "handoff" / "x.exe", "x");
    Check(HandOffDelete({base / "handoff" / "x.exe"}, {base / "handoff"}), "hand-off started");
    bool gone = false;
    for (int i = 0; i < 100 && !gone; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      gone = !fs::exists(base / "handoff", ec);
    }
    Check(gone, "hand-off: the file and its folder are gone after a moment");
    fs::remove_all(base, ec);
  }

  // The release signature: RFC 8032's test vectors for Ed25519 (section 7.1, TEST 1, 2 and 3).
  {
    struct Vector {
      const char* key;
      const char* message;
      const char* signature;
    };
    static const Vector kVectors[] = {
        {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46b"
         "d25bf5f0595bbe24655141438e7a100b"},
        {"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c"
         "387b2eaeb4302aeeb00d291612bb0c00"},
        {"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
         "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc659"
         "4a7c15e9716ed28dc027beceea1ec40a"},
    };
    for (const Vector& v : kVectors) {
      Ed25519PublicKey key;
      Ed25519Signature sig;
      std::vector<uint8_t> msg(std::strlen(v.message) / 2);
      Check(ParsePublicKeyText(v.key, key) && ParseSignatureText(std::string(v.signature) + "\r\n", sig) &&
                (msg.empty() || ParseHex(v.message, msg.data(), msg.size())),
            "signature: parsing a test vector");
      Check(VerifyEd25519(key, msg.data(), msg.size(), sig), std::string("signature: RFC 8032 vector, message '") + v.message + "'");
      std::vector<uint8_t> other = msg;
      other.push_back(0);
      Check(!VerifyEd25519(key, other.data(), other.size(), sig), "signature: a changed message is refused");
      Ed25519Signature bad = sig;
      bad[10] ^= 1;
      Check(!VerifyEd25519(key, msg.data(), msg.size(), bad), "signature: a changed signature is refused");
      Ed25519PublicKey wrong = key;
      wrong[3] ^= 1;
      Check(!VerifyEd25519(wrong, msg.data(), msg.size(), sig), "signature: another key is refused");
    }
    Ed25519PublicKey k;
    Ed25519Signature s;
    Check(!ParsePublicKeyText("abcd", k) && !ParseSignatureText(std::string(127, 'a'), s) &&
              !ParsePublicKeyText(std::string(63, 'a') + "g", k),
          "signature: wrong lengths and non-hex text are refused");
  }

  // The game-code build.
  {
    Sha256 s;
    s.Update("abc", 3);
    const Sha256Digest d = s.Final();
    Check(ToHex(d.data(), d.size()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    const std::string m(1000000, 'a');
    s.Update(m.data(), m.size());
    const Sha256Digest d2 = s.Final();
    Check(ToHex(d2.data(), d2.size()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
          "sha256 a million a");
    Check(QuoteCommand({"C:\\a b\\c.exe", "x", "say \"hi\"", "end\\"}) ==
              "\"C:\\a b\\c.exe\" x \"say \\\"hi\\\"\" end\\",
          "command line quoting (MSVC rules)");
    const fs::path base = scratch / "gamebuild";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
#if defined(_WIN32)
    Process proc;
    std::string err;
    const char* comspec = std::getenv("ComSpec");
    const bool started = comspec && proc.Start({comspec, "/c", "echo hello& exit 3"}, base, base / "p.log", {}, &err);
    const int code = started ? proc.Wait() : -1;
    std::ifstream pl(base / "p.log");
    std::string first;
    std::getline(pl, first);
    Check(started && code == 3 && first.rfind("hello", 0) == 0, "a tool runs, its output in the log, its exit code " + err);
#else
    {
      // POSIX: fork / exec, the log, the exit code, and a "NAME+" variable prepended to.
      Process proc;
      std::string err;
      setenv("FM4SETUP_TEST_LIST", "b", 1);
      const bool started = proc.Start({"/bin/sh", "-c", "echo hello; echo \"$FM4SETUP_TEST_LIST\"; exit 3"}, base,
                                      base / "p.log", {{"FM4SETUP_TEST_LIST+", "a"}}, &err);
      const int code = started ? proc.Wait() : -1;
      std::ifstream pl(base / "p.log");
      std::string first, second;
      std::getline(pl, first);
      std::getline(pl, second);
      Check(started && code == 3 && first == "hello" && second == "a:b",
            "a tool runs, its output in the log, its exit code, a list prepended to (" + second + ") " + err);
      Process slow;
      Check(slow.Start({"/bin/sh", "-c", "sleep 30"}, base, base / "s.log", {}, &err) && !slow.Poll(nullptr),
            "a tool still running polls as running");
      slow.Kill();
      int killed = 0;
      Check(slow.Poll(&killed) && killed != 0, "a killed tool has exited (" + std::to_string(killed) + ")");
    }
#endif
    // The plan for the repo's own generated code (when it is there): every listed source, three DLLs,
    // no absolute path in what reaches the objects but the prefix-mapped ones.
    const fs::path gen = repo / "fm4" / "generated";
    if (fs::exists(gen / "default" / "sources.cmake", ec)) {
      GameBuildInputs in;
      in.target = GameBuildTarget::kWindows;  // on any host: the dev build on Windows makes both plans
      in.clang = "C:/kit/bin/clang.exe";
      in.lld = "C:/kit/bin/lld-link.exe";
      in.clang_include = "C:/kit/lib/clang/22/include";
      in.sdk_include = "C:/kit/include";
      in.runtime_lib = "C:/kit/lib/rexruntime.lib";
      in.generated = gen;
      in.slots = "C:/kit/fm4_game_slots.cpp";
      in.work = base / "work";
      const GameBuildPlan plan = PlanGameBuild(in);
      size_t total = 0;
      for (const GameModule& m : kGameModules) {
        std::ifstream sc(gen / m.dir / "sources.cmake");
        std::string line;
        while (std::getline(sc, line)) total += line.find(".cpp") != std::string::npos;
      }
      Check(plan.error.empty() && plan.links.size() == 3 && plan.compiles.size() == total + 1,
            "game build plan: " + std::to_string(plan.compiles.size()) + " compiles (the listed sources + the hook slots), 3 links");
      bool mapped = !plan.compiles.empty();
      for (const CompileStep& c : plan.compiles) {
        const std::string all = QuoteCommand(c.args);
        mapped = mapped && all.find("-ffile-prefix-map=") != std::string::npos &&
                 all.find("-mno-incremental-linker-compatible") != std::string::npos &&
                 c.object.find(':') == std::string::npos;
      }
      Check(mapped, "game build plan: prefix maps, no timestamp, relative objects");
      Check(!plan.links.empty() && QuoteCommand(plan.links[0].args).find("/Brepro") != std::string::npos,
            "game build plan: a reproducible link");
      // The CPU levels: x86-64-v2 as before, x86-64-v3 marked in the DLL's header; neither fuses
      // a multiply and an add of its own.
      bool v2_flags = !plan.compiles.empty(), no_version = !plan.links.empty();
      for (const CompileStep& c : plan.compiles) {
        const std::string all = QuoteCommand(c.args);
        v2_flags = v2_flags && all.find("-march=x86-64-v2 -msse4.1") != std::string::npos &&
                   all.find("-ffp-contract=off") != std::string::npos;
      }
      for (const LinkStep& l : plan.links) no_version = no_version && QuoteCommand(l.args).find("/version:") == std::string::npos;
      in.level = CpuLevel::kV3;
      const GameBuildPlan plan3 = PlanGameBuild(in);
      bool v3_flags = plan3.compiles.size() == plan.compiles.size(), v3_version = plan3.links.size() == 3;
      for (const CompileStep& c : plan3.compiles) {
        const std::string all = QuoteCommand(c.args);
        v3_flags = v3_flags && all.find("-march=x86-64-v3") != std::string::npos &&
                   all.find("x86-64-v2") == std::string::npos && all.find("-ffp-contract=off") != std::string::npos;
      }
      for (const LinkStep& l : plan3.links) v3_version = v3_version && QuoteCommand(l.args).find("/version:3.0") != std::string::npos;
      Check(v2_flags && no_version, "game build plan x86-64-v2: its flags, no fused multiply-adds, no image version");
      Check(v3_flags && v3_version, "game build plan x86-64-v3: its flags, no fused multiply-adds, image version 3");
      // The Linux plan: ELF shared objects, position-independent with the SDK's large code model, the
      // main module's exports from the version script only, no build id, relative inputs, run as ld.lld.
      GameBuildInputs lin = in;
      lin.target = GameBuildTarget::kLinux;
      lin.level = CpuLevel::kV2;
      lin.clang = "/kit/bin/clang";
      lin.lld = "/kit/bin/lld";
      lin.clang_include = "/kit/lib/clang/22/include";
      lin.sdk_include = "/kit/include";
      lin.runtime_lib = "/game/librexruntime.so";
      lin.slots = "/kit/fm4_game_slots.cpp";
      Check(!PlanGameBuild(lin).error.empty(), "linux game build plan: refused without the version script");
      lin.version_script = "/kit/fm4_game.map";
      const GameBuildPlan lp = PlanGameBuild(lin);
      bool l_flags = lp.error.empty() && lp.compiles.size() == plan.compiles.size() && lp.links.size() == 3;
      for (const CompileStep& c : lp.compiles) {
        const std::string all = QuoteCommand(c.args);
        l_flags = l_flags && all.find("--target=x86_64-pc-linux-gnu") != std::string::npos &&
                  all.find(" -fPIC ") != std::string::npos && all.find("-mcmodel=large") != std::string::npos &&
                  all.find("-ffreestanding") != std::string::npos && all.find("-gcodeview") == std::string::npos &&
                  all.find("-ffile-prefix-map=") != std::string::npos && c.object.ends_with(".o") &&
                  (c.module == "default") == (all.find("-fvisibility=hidden") == std::string::npos);
      }
      Check(l_flags, "linux game build plan: ELF objects, PIC with the large code model, the facades' symbols hidden");
      bool l_links = lp.links.size() == 3;
      for (size_t i = 0; i < lp.links.size(); ++i) {
        const LinkStep& l = lp.links[i];
        const std::string all = QuoteCommand(l.args);
        l_links = l_links && l.args[0] == "ld.lld" && l.program == "/kit/bin/lld" && l.dll.ends_with(".so") &&
                  all.find("--build-id=none") != std::string::npos && all.find("--no-relax") != std::string::npos &&
                  all.find("-soname " + l.dll) != std::string::npos && l.args.back() == "librexruntime.so" &&
                  (all.find("--version-script=fm4_game.map") != std::string::npos) == (i == 0);
      }
      Check(l_links && lp.links[0].dll == "fm4_game.so" && lp.links[1].dll == "fm4_XMediaFacade_default.so",
            "linux game build plan: shared objects linked by ld.lld, the main module's exports from its version script");
      lin.level = CpuLevel::kV3;
      bool l3 = true;
      for (const CompileStep& c : PlanGameBuild(lin).compiles) l3 = l3 && QuoteCommand(c.args).find("-march=x86-64-v3") != std::string::npos;
      Check(l3, "linux game build plan x86-64-v3");
    }
    const CpuLevel host = HostCpuLevel();
    Check(host == CpuLevel::kV2 || host == CpuLevel::kV3, std::string("this PC's CPU level: ") + CpuLevelName(host));
    // Expected hashes: a DLL that matches, one that differs, one missing; a set per CPU level.
    fs::create_directories(base / "v3", ec);
    std::ofstream(base / "fm4_game.dll", std::ios::binary) << "game";
    std::ofstream(base / "fm4_XMediaFacade_default.dll", std::ios::binary) << "x";
    std::ofstream(base / "v3" / "fm4_game.dll", std::ios::binary) << "game v3";
    std::ofstream(base / "exp.json", std::ios::binary)
        << ExpectedHashesJson({{CpuLevel::kV2, base}, {CpuLevel::kV3, base / "v3"}}, GameBuildTarget::kWindows);
    std::map<std::string, std::string> exp, exp3;
    std::string jerr, jerr3;
    Check(ReadExpectedHashes(base / "exp.json", CpuLevel::kV2, exp, &jerr) &&
              exp["fm4_game.dll"] == Sha256File(base / "fm4_game.dll"),
          "expected hashes: written and read back " + jerr);
    Check(ReadExpectedHashes(base / "exp.json", CpuLevel::kV3, exp3, &jerr3) &&
              exp3["fm4_game.dll"] == Sha256File(base / "v3" / "fm4_game.dll") && exp3["fm4_game.dll"] != exp["fm4_game.dll"],
          "expected hashes: the x86-64-v3 set read back " + jerr3);
    // The form earlier (one flat set): the x86-64-v2 build's, no x86-64-v3 set.
    std::ofstream(base / "flat.json", std::ios::binary) << "{\"fm4_game.dll\": \"" + exp["fm4_game.dll"] + "\"}";
    std::map<std::string, std::string> flat;
    Check(ReadExpectedHashes(base / "flat.json", CpuLevel::kV2, flat, nullptr) && flat["fm4_game.dll"] == exp["fm4_game.dll"] &&
              !ReadExpectedHashes(base / "flat.json", CpuLevel::kV3, flat, nullptr),
          "expected hashes: an older file holds the x86-64-v2 set only");
    std::ofstream(base / "fm4_XMediaFacade_default.dll", std::ios::binary) << "changed";
    const std::vector<std::string> bad = HashMismatches(base, exp, GameBuildTarget::kWindows);
    Check(bad.size() == 2 && bad[0] == "fm4_XMediaFacade_default.dll" && bad[1] == "fm4_SpeechFacade_default.dll",
          "expected hashes: a changed and a missing DLL are found");
    // The code generator's progress: its log lines (as it writes them, SDK patch 0139's run) at a PC 60 times
    // slower than the one timed, polled every second. The bar never goes down, moves through the long GapFill
    // step, and ends at 100 %.
    {
      CodegenProgress cp;
      const struct {
        double at;
        const char* line;
      } lines[] = {{0.43, "  phase  default.xex: Register\n"}, {0.46, "  phase  default.xex: Scan\n"},
                   {0.47, "  phase  default.xex: Discover\n"}, {1.68, "  phase  default.xex: GapFill\n"},
                   {4.74, "  phase  default.xex: Merge\n"}, {4.76, "  phase  default.xex: Validate\n"},
                   {4.83, "  phase  XMediaFacade_default.xex: Register\n"},
                   {5.36, "  phase  SpeechFacade_default.xex: Register\n"}, {5.64, "  start  default.xex\n"},
                   {5.64, "  phase  default.xex: Write\n"}, {7.86, "  done   default.xex (7.7s)\n"},
                   {8.16, "  done   XMediaFacade_default.xex (3.4s)\n"},
                   {8.45, "  done   SpeechFacade_default.xex (3.1s)\n"},
                   {8.54, "Codegen summary: 500 written, 3 unchanged, 0 deleted, 0 module(s) up to date\n"}};
      std::string log;
      size_t next = 0;
      double last = 0, gap_from = -1, gap_to = -1;
      bool rising = true;
      for (int s = 0; s <= 530; ++s) {
        while (next < std::size(lines) && lines[next].at * 60 <= s) log += lines[next++].line;
        cp.Feed(log, s);
        const double f = cp.Fraction(s);
        rising = rising && f >= last;
        last = f;
        if (s == 101 + 30) gap_from = f;   // 30 s into GapFill (it starts at 1.68 x 60)
        if (s == 101 + 150) gap_to = f;    // 2 min later, still in it
      }
      Check(rising && last > 0.999 && gap_to - gap_from > 0.2 && cp.SpeedFactor() > 55 && cp.SpeedFactor() < 65,
            "code generator progress: rises with the clock through GapFill to 100 % (" + std::to_string(gap_from) +
                " -> " + std::to_string(gap_to) + ", speed " + std::to_string(cp.SpeedFactor()) + ")");
    }
    fs::remove_all(base, ec);
  }
  std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
