// Photo mode's BigShot, saved to the PC (addresses of
// default.xex 0.0.4.8). A feature of the Xbox 360 game brought back, built in, no setting.
//
//  - The gate. The photo menu (CPhotoModeBase, input sub_825B98A0, builders sub_825B78A0 /
//    sub_825B7ED8) adds the size item (RB: STANDARD / BIG SHOT, the flag at +388) only when
//    sub_825B3C50 is true: the primary profile signed in to Xbox Live (CGamerProfile +28, from
//    XamUserGetSigninState == 2; the SDK says 1, signed in locally) and a cache:\ device. The
//    port mounts cache: always (Fm4App::MountCacheDevices) and is never on Live: true here.
//  - The capture is the game's own: CPopupExportUploadBigshot's render step (sub_825B41D0)
//    asks sub_824541E0(link, 3840, 2160, "CACHE:\ForzaBigshot.bmp", 1); the render thread draws 3 x 3
//    tiles of 1280x720, each 96 passes (lens / jitter samples), resolves each finished tile into
//    guest memory, and its CPU writes the tile's rows into the BMP (sub_828745E8, 24-bit, top-down);
//    sub_82442850 ends it and closes the BMP. The CPU reads a destination resolved the same way
//    pass after pass: readback_resolve = "fast" would hand it the pass before, so
//    every write-back is exact from the request to the end (gpu\shadow_capture.h ExactWritebacks).
//  - The upload (popup 2's step, sub_825A5BC0: opens the BMP, hands it to the forzamotorsport.net
//    service sub_826CCF80 and keeps the task at +0x250; the tick sub_825A17A8 writes the task's
//    result into the status global 0x82D6BC08, the popup closes once it is not 6 and the result
//    dialog, sub_825BDF30 event 11, says success for a status >= 0, failure below) is replaced: a
//    worker turns the BMP into "FM4 BigShot <date> <time>.png" in the screenshots folder (F12's
//    PNG writer, gpu\screenshot.h), deletes the BMP and sets the status (0, or E_FAIL). With no task
//    at +0x250 the tick leaves the status alone.
//  - The BMP is deleted through the file system (RemoveCacheFile), never behind it (a
//    delete on the host only left its entry in the file system's tree, and every later capture's
//    create of the name was refused, 0xC0000022, until a restart). The capture's request deletes a
//    BMP left from before, and the save converts only a BMP written since the request, of the size
//    asked for, so an old picture is never saved as the new one.
//  - The loading bar (reopened): the tick fills its second half from the upload task, so
//    with no task it stopped at 50%; the worker fills it from the save's progress instead and holds
//    it full for a moment before the status lets the popup close (Bar, Save).
//  - The texts that named the upload say where the photo goes (OverrideString).
#include "game/bigshot.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <rex/filesystem/devices/host_path_entry.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/thread/mutex.h>

#include "app/path_text.h"
#include "game/guest_call.h"
#include "gpu/screenshot.h"
#include "gpu/shadow_capture.h"

REX_EXTERN(__imp__sub_824541E0);
REX_EXTERN(__imp__sub_82442850);

namespace fm4::bigshot {
namespace {

using Clock = std::chrono::steady_clock;
using guest::Load32;
using guest::Store32;

constexpr uint32_t kStatus = 0x82D6BC08;     // the export's status: 6 while it runs
constexpr uint32_t kStatusRunning = 6;
constexpr uint32_t kStatusDone = 0;
constexpr uint32_t kStatusFailed = 0x80004005;  // E_FAIL (0x80514305 would ask to overwrite)
constexpr uint32_t kPopupPath = 0x290;       // the popup's file name (std::string: size +0x10, capacity +0x14)
constexpr const char* kDefaultFile = "ForzaBigshot.bmp";
constexpr uint32_t kPopupVtable = 0x82043144;  // CPopupExportUploadBigshot (constructor sub_825B8188)
constexpr uint32_t kPopupBar = 0x24C;        // the loading bar (made by slot 5, sub_825B41D0)
constexpr uint32_t kPopupRendered = 0x254;   // float: the render's share done, 0..1
constexpr uint32_t kBarValue = 208;          // float: the bar's value (sub_8239DAF0)

// The save's share of the bar: reading the BMP, then encoding the PNG (deleting the BMP is quick).
constexpr double kReadShare = 0.1;
constexpr auto kBarTick = std::chrono::milliseconds(15);
constexpr auto kFullHold = std::chrono::milliseconds(400);  // the bar shown full before the result box

std::mutex g_mutex;
std::filesystem::path g_cache;  // the cache: device's folder
rex::filesystem::VirtualFileSystem* g_vfs = nullptr;  // the file system it is mounted in
Clock::time_point g_requested{};
std::atomic<bool> g_saving{false};

// The last capture asked for (sub_824541E0): when, on the file clock, and its size. The save takes
// a BMP written since then, of that size, and nothing else. A little slack for file systems that
// keep times coarsely (FAT: 2 s).
struct Request {
  std::filesystem::file_time_type time{};
  uint32_t width = 0, height = 0;
};
Request g_request;
constexpr auto kTimeSlack = std::chrono::seconds(3);
std::atomic<uint32_t> g_aside{0};  // the renamed-aside BMPs' numbers
// Encoding seconds per megapixel, for a bar without the encoder's progress (Linux): a guess at the
// first save, then the last save's.
std::atomic<double> g_encode_seconds_per_mp{0.25};

// carflow.str entries (the original English text in the comment); the globals hold the string ids,
// filled by static initialisers (0x82D1A630 on) from the IDS_ names.
struct Entry {
  uint32_t global;
  const char* text;
};
constexpr Entry kEntries[] = {
    // IDS_Photo_ConfirmExport_Msg: "You are about to create a large photo and upload it to
    // ForzaMotorsport.net.  This process can take a bit of time.  Are you sure you want to continue?"
    {0x82DE14A8, "You are about to create a Big Shot photo. This can take a bit of time. Are you sure you "
                 "want to continue?"},
    // IDS_Photo_BigShot_Msg (the progress popups' text): "This photo will be automatically uploaded
    // to ForzaMotorsport.net where you can access and download it."
    {0x82DE14C0, "This photo will be saved to your Screenshots folder."},
    // IDS_BigShot_Upload_Success: "Your Big Shot photo was successfully uploaded to the
    // ForzaMotorsport.net server. You can retrieve it from there later."
    {0x82DE1590, "Big Shot saved to your Screenshots folder."},
    // IDS_BigShot_Upload_Failure: "Your Big Shot photo was NOT successfully uploaded to the
    // ForzaMotorsport.net server. Make sure you have a connection to Xbox LIVE and try again later."
    {0x82DE15CC, "The Big Shot could not be saved. Check that your disk has room."},
};

bool IsCarFlow(const uint8_t* base, uint32_t table) {
  if (!table) return false;
  const char* name = reinterpret_cast<const char*>(base + table);
  constexpr std::string_view kCarFlow = "carflow";
  for (size_t i = 0; i <= kCarFlow.size(); ++i) {
    const char c = name[i];
    if (i == kCarFlow.size()) return c == '\0';
    const char lower = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    if (lower != kCarFlow[i]) return false;
  }
  return false;
}

// The popup's guest path ("CACHE:\ForzaBigshot.bmp") -> the file's name in the cache folder.
std::string FileName(const uint8_t* base, uint32_t popup) {
  const uint32_t str = popup + kPopupPath;
  const uint32_t size = Load32(base, str + 0x10);
  const uint32_t capacity = Load32(base, str + 0x14);
  if (size == 0 || size > 260) return kDefaultFile;
  const uint32_t chars = capacity >= 0x10 ? Load32(base, str) : str;
  std::string path(reinterpret_cast<const char*>(base + chars), size);
  const size_t colon = path.find(':');
  std::string device = colon == std::string::npos ? std::string() : path.substr(0, colon);
  std::transform(device.begin(), device.end(), device.begin(),
                 [](char c) { return char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
  if (device != "cache") {
    REXLOG_WARN("[bigshot] unexpected export path {}; {} in cache: is used", path, kDefaultFile);
    return kDefaultFile;
  }
  std::string name = path.substr(colon + 1);
  while (!name.empty() && (name.front() == '\\' || name.front() == '/')) name.erase(0, 1);
  if (name.empty() || name.find_first_of("\\/") != std::string::npos) return kDefaultFile;
  return name;
}

// The file in `folder` named `name` ignoring case (the guest's names are case-blind; the Linux
// build's folders are not), or `folder / name`.
std::filesystem::path FindFile(const std::filesystem::path& folder, const std::string& name) {
  auto lower = [](std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](char c) { return char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    return s;
  };
  const std::string wanted = lower(name);
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (lower(fm4::PathText(entry.path().filename())) == wanted) return entry.path();
  }
  return folder / name;
}

// Deletes the cache: file `name` (the BMP) through the file system, so its tree and the host agree:
// the host file goes and so does its entry. Up to 0.7.6 the save deleted it on the host only; the
// entry stayed, and the next capture's create of the name was refused. The file is
// renamed aside first, so the name is free at once even where a delete waits for every handle to
// close (a delete without POSIX semantics - FAT, exFAT, some network folders - while a virus
// scanner reads the new file). Not while the game has it open (the capture writing it).
enum class Removed { kNone, kRemoved, kFailed };
Removed RemoveCacheFile(const std::string& name, std::string* why) {
  rex::filesystem::VirtualFileSystem* vfs = nullptr;
  std::filesystem::path folder;
  {
    std::lock_guard lock(g_mutex);
    vfs = g_vfs;
    folder = g_cache;
  }
  if (!vfs || folder.empty()) {
    *why = "no cache: device";
    return Removed::kFailed;
  }
  std::filesystem::path host = FindFile(folder, name);
  // The file system's own lock: no guest open or close of the entry meanwhile (VirtualFileSystem's
  // opens and the last close of a File hold it).
  auto region = rex::thread::global_critical_region::AcquireDirect();
  rex::filesystem::Entry* entry = vfs->ResolvePath("cache:\\" + name);
  if (entry) {
    if (entry->open_files() > 0) {
      *why = "the game has it open";
      return Removed::kFailed;
    }
    if (const auto* h = dynamic_cast<const rex::filesystem::HostPathEntry*>(entry)) host = h->host_path();
  }
  std::error_code ec;
  const bool existed = std::filesystem::exists(host, ec);
  if (existed) {
    std::filesystem::path aside = host;
    aside += ".old" + std::to_string(g_aside.fetch_add(1) + 1);
    std::filesystem::rename(host, aside, ec);
    std::error_code removed;
    std::filesystem::remove(ec ? host : aside, removed);  // renamed aside, or (that refused) in place
  }
  // Its entry: with the host file gone the delete drops it from the tree (SDK patch 0190).
  if (entry && !entry->Delete()) {
    *why = "its entry stayed";
    return Removed::kFailed;
  }
  const bool gone = !std::filesystem::exists(host, ec) && !ec;
  if (!gone) {
    *why = "the file stayed";
    return Removed::kFailed;
  }
  return existed || entry ? Removed::kRemoved : Removed::kNone;
}

uint32_t Read16(const std::vector<uint8_t>& d, size_t at) { return d[at] | d[at + 1] << 8; }
uint32_t Read32(const std::vector<uint8_t>& d, size_t at) {
  return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | uint32_t(d[at + 3]) << 24;
}

// A 24-bit uncompressed BMP (top-down or bottom-up) -> 8-bit B, G, R rows, top first. `progress`
// is told the share of the file read.
bool ReadBmp(const std::filesystem::path& path, uint32_t* width, uint32_t* height,
             std::vector<uint8_t>* bgr, std::string* why, const std::function<void(double)>& progress) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    *why = "not found";
    return false;
  }
  const std::streamoff size = file.tellg();
  file.seekg(0);
  std::vector<uint8_t> data(size > 0 ? size_t(size) : 0);
  constexpr size_t kChunk = size_t(4) << 20;
  for (size_t at = 0; at < data.size(); at += kChunk) {
    const size_t n = std::min(kChunk, data.size() - at);
    if (!file.read(reinterpret_cast<char*>(data.data() + at), std::streamsize(n))) {
      *why = "could not be read";
      return false;
    }
    progress(double(at + n) / double(data.size()));
  }
  if (data.size() < 54 || data[0] != 'B' || data[1] != 'M') {
    *why = "not a BMP";
    return false;
  }
  const uint32_t offset = Read32(data, 10);
  const int32_t w = int32_t(Read32(data, 18)), h = int32_t(Read32(data, 22));
  const uint32_t bits = Read16(data, 28), compression = Read32(data, 30);
  if (w <= 0 || h == 0 || bits != 24 || compression != 0) {
    *why = "unexpected format";
    return false;
  }
  const uint32_t rows = uint32_t(h < 0 ? -h : h), columns = uint32_t(w);
  const size_t stride = (size_t(columns) * 3 + 3) & ~size_t(3);
  if (offset + stride * rows > data.size()) {
    *why = "short file";
    return false;
  }
  bgr->resize(size_t(columns) * rows * 3);
  for (uint32_t y = 0; y < rows; ++y) {
    const uint32_t from = h < 0 ? y : rows - 1 - y;
    std::memcpy(bgr->data() + size_t(y) * columns * 3, data.data() + offset + stride * from,
                size_t(columns) * 3);
  }
  *width = columns;
  *height = rows;
  return true;
}

float LoadFloat(const uint8_t* base, uint32_t address) { return std::bit_cast<float>(Load32(base, address)); }

// The popup's loading bar. Its tick, sub_825A17A8, sets it every frame (sub_8239DAF0, the float at
// bar+208) to 0.5 x the render's share (popup+596: 0..1 from event 14/8 while the tiles render,
// 1.0 once done) + 0.5 x the upload task's share (sub_826C8E50 of popup+592, clamped to 0..1)
// (0x825A182C-0x825A184C). The upload is replaced and there is no task, so its half stayed empty
// and the bar stopped at 50%. The save's share goes into the first term instead:
// popup+596 = start + (2 - start) x share takes the bar from where the render left it to 100%.
// Written only while the popup is up: the status still 6 (it closes once it is not) and its vtable.
class Bar {
 public:
  Bar(uint8_t* base, uint32_t popup) : base_(base), popup_(popup) {
    if (Up()) start_ = std::clamp(LoadFloat(base, popup + kPopupRendered), 0.0f, 1.0f);
  }
  bool Up() const {
    return Load32(base_, kStatus) == kStatusRunning && Load32(base_, popup_) == kPopupVtable;
  }
  float start() const { return start_; }
  void Show(double share) {
    if (!Up()) return;
    const float rendered = start_ + (2.0f - start_) * float(std::clamp(share, 0.0, 1.0));
    Store32(base_, popup_ + kPopupRendered, std::bit_cast<uint32_t>(rendered));
    Note();
  }
  // The value the tick last set, in percent (-1: no bar); noted in the log when it moved on 5 or
  // more, and at the end.
  int GameValue() const {
    const uint32_t bar = Load32(base_, popup_ + kPopupBar);
    if (!bar || !Up()) return -1;
    return int(std::lround(LoadFloat(base_, bar + kBarValue) * 100.0f));
  }
  void Note(bool always = false) {
    const int value = GameValue();
    if (value < 0 || (!always && value < last_ + 5)) return;
    if (!notes_.empty()) notes_ += ' ';
    notes_ += std::to_string(value);
    last_ = value;
  }
  const std::string& notes() const { return notes_; }

 private:
  uint8_t* base_;
  uint32_t popup_;
  float start_ = 1.0f;
  int last_ = -100;
  std::string notes_;
};

// The save, on a worker of its own; this thread fills the bar meanwhile, holds it full for a moment
// and then sets the status (the popup closes and the result box shows).
void Save(uint8_t* base, uint32_t popup, std::filesystem::path bmp, std::string name, Request request) {
  const Clock::time_point start = Clock::now();
  Bar bar(base, popup);
  bar.Note(true);

  std::atomic<double> share{0.0};            // the save's real progress
  std::atomic<bool> encoder_told{false};     // the encoder reports its rows (WIC)
  std::atomic<int64_t> encode_start_us{-1};  // since `start`
  std::atomic<bool> finished{false};
  uint32_t width = 0, height = 0;
  std::string why;
  std::filesystem::path png;
  int64_t read_ms = 0, encode_ms = 0;
  auto since = [start] {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
  };
  std::thread work([&] {
    std::vector<uint8_t> bgr;
    // Only this capture's BMP: written since its request, of the size asked for.
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(bmp, ec);
    const bool fresh = ec || request.time == std::filesystem::file_time_type{} ||
                       written + kTimeSlack >= request.time;  // (no time: ReadBmp tells)
    if (!fresh) {
      why = "an older picture, not this Big Shot's";
    } else if (ReadBmp(bmp, &width, &height, &bgr, &why, [&](double f) { share.store(kReadShare * f); }) &&
               request.width && (width != request.width || height != request.height)) {
      why = "a picture of " + std::to_string(width) + "x" + std::to_string(height) + ", not the " +
            std::to_string(request.width) + "x" + std::to_string(request.height) + " asked for";
    } else if (why.empty()) {
      read_ms = since() / 1000;
      encode_start_us.store(since());
      png = fm4::gpu::WritePicture("FM4 BigShot", width, height, bgr, [&](double f) {
        encoder_told.store(true);
        share.store(kReadShare + (1.0 - kReadShare) * f);
      });
      encode_ms = since() / 1000 - read_ms;
      if (png.empty()) why = "the PNG could not be written";
    }
    std::string not_removed;
    if (RemoveCacheFile(name, &not_removed) == Removed::kFailed) {
      REXLOG_WARN("[bigshot] could not delete {}: {}", fm4::PathText(bmp), not_removed);
    }
    finished.store(true);
  });

  // While it saves: the real share; while an encoder that does not report works (Linux), a share by
  // the time it should take, slowing as it nears the end so it never stops short or runs ahead.
  double shown = 0.0;
  while (!finished.load()) {
    double target = share.load();
    const int64_t encode_from = encode_start_us.load();
    if (encode_from >= 0 && !encoder_told.load() && width && height) {
      const double expected = g_encode_seconds_per_mp.load() * double(width) * height / 1e6;
      const double t = double(since() - encode_from) / 1e6;
      const double estimate = 1.0 - std::exp(-2.3 * t / std::max(expected, 0.05));  // 90% at `expected`
      target = std::max(target, kReadShare + (1.0 - kReadShare) * 0.97 * estimate);
    }
    shown += (std::max(target, shown) - shown) * 0.35;
    bar.Show(shown);
    std::this_thread::sleep_for(kBarTick);
  }
  work.join();
  if (!png.empty() && !encoder_told.load() && encode_ms > 0) {
    g_encode_seconds_per_mp.store(double(encode_ms) / 1000.0 / (double(width) * height / 1e6));
  }

  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
  if (!png.empty()) {
    // The rest of the way quickly, then full for a moment.
    while (shown < 0.995 && bar.Up()) {
      shown += (1.0 - shown) * 0.5;
      bar.Show(shown);
      std::this_thread::sleep_for(kBarTick);
    }
    bar.Show(1.0);
    std::this_thread::sleep_for(kFullHold);
    bar.Note(true);
    REXLOG_INFO("[bigshot] {}x{} saved: {} ({} ms: read {} ms, encode {} ms; then the bar full for {} ms)",
                width, height, fm4::PathText(png), ms, read_ms, encode_ms, kFullHold.count());
    REXLOG_INFO("[bigshot] loading bar, the game's value in %: {}", bar.notes());
    Store32(base, kStatus, kStatusDone);
  } else {
    REXLOG_ERROR("[bigshot] not saved ({}): {}", fm4::PathText(bmp), why);
    Store32(base, kStatus, kStatusFailed);
  }
  g_saving.store(false);
}

}  // namespace

void SetCacheFolder(rex::filesystem::VirtualFileSystem* vfs, const std::filesystem::path& folder) {
  std::lock_guard lock(g_mutex);
  g_vfs = vfs;
  g_cache = folder;
}

bool OverrideString(PPCContext& ctx, uint8_t* base) {
  const uint32_t id = ctx.r5.u32;
  if (!id || !IsCarFlow(base, ctx.r4.u32)) return false;  // ids are 16-bit hashes: check the table
  for (const Entry& e : kEntries) {
    if (Load32(base, e.global) != id) continue;
    const uint32_t out = ctx.r3.u32;
    guest::Guest g(ctx, base);
    Store32(base, out, g.String(e.text));
    ctx.r3.u64 = out;
    return true;
  }
  return false;
}

}  // namespace fm4::bigshot

using namespace fm4::bigshot;

// The size item's gate (the photo menu): Xbox Live and cache:\ -> true.
REX_HOOK_RAW(sub_825B3C50) {
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) REXLOG_INFO("[bigshot] photo mode: the size item (STANDARD / BIG SHOT) offered");
  ctx.r3.u64 = 1;
}

// The capture's request (r3 = link, r4 / r5 = width / height, then the BMP's path): every
// write-back exact until it ends. A BMP left from before (a save that could not delete it, a crash)
// is deleted first, and the request noted, so the save takes only this capture's picture. (The one
// caller, sub_825B41D0, passes the popup's path, CACHE:\ForzaBigshot.bmp.)
REX_HOOK_RAW(sub_824541E0) {
  const uint32_t width = ctx.r4.u32, height = ctx.r5.u32;
  {
    std::lock_guard lock(g_mutex);
    g_requested = Clock::now();
    g_request = {std::filesystem::file_time_type::clock::now(), width, height};
  }
  if (!g_saving.load()) {
    std::string why;
    switch (RemoveCacheFile(kDefaultFile, &why)) {
      case Removed::kRemoved:
        REXLOG_INFO("[bigshot] an earlier {} deleted before the capture", kDefaultFile);
        break;
      case Removed::kFailed:
        REXLOG_WARN("[bigshot] an earlier {} could not be deleted before the capture: {}", kDefaultFile, why);
        break;
      case Removed::kNone:
        break;
    }
  }
  fm4::gpu::ExactWritebacks(true);
  REXLOG_INFO("[bigshot] capture of {}x{} started; write-backs exact meanwhile", width, height);
  __imp__sub_824541E0(ctx, base);
}

// The capture's end (render thread): the BMP closed; write-backs as the settings say.
REX_HOOK_RAW(sub_82442850) {
  __imp__sub_82442850(ctx, base);
  fm4::gpu::ExactWritebacks(false);
  double seconds = 0;
  {
    std::lock_guard lock(g_mutex);
    if (g_requested != Clock::time_point{}) {
      seconds = std::chrono::duration<double>(Clock::now() - g_requested).count();
    }
    g_requested = {};
  }
  REXLOG_INFO("[bigshot] capture ended after {:.1f} s; write-backs as set", seconds);
}

// Popup 2's upload step (r3 = the popup): the BMP saved as a PNG instead, on a worker thread; the
// status global tells the popup when it is done.
REX_HOOK_RAW(sub_825A5BC0) {
  const uint32_t popup = ctx.r3.u32;
  fm4::gpu::ExactWritebacks(false);  // (the capture's end did; in case it did not run)
  Store32(base, kStatus, kStatusRunning);  // (a second BigShot in the same photo mode: anew)
  std::filesystem::path folder;
  Request request;
  {
    std::lock_guard lock(g_mutex);
    folder = g_cache;
    request = g_request;
  }
  const std::string name = FileName(base, popup);
  if (folder.empty()) {
    REXLOG_ERROR("[bigshot] no cache: folder; not saved");
    Store32(base, kStatus, kStatusFailed);
    return;
  }
  if (g_saving.exchange(true)) {
    REXLOG_WARN("[bigshot] a BigShot is still being saved; this one is not");
    Store32(base, kStatus, kStatusFailed);
    return;
  }
  const std::filesystem::path bmp = FindFile(folder, name);
  REXLOG_INFO("[bigshot] saving {} as a PNG (no upload); popup {:08X} (vtable {:08X}), render share {:.2f}",
              fm4::PathText(bmp), popup, Load32(base, popup), LoadFloat(base, popup + kPopupRendered));
  std::thread([base, popup, bmp, name, request] { Save(base, popup, bmp, name, request); }).detach();
}
