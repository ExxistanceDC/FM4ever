// The paint room's room (LT on the paint screens' main bar
// opens its room list; see paint_room.h).
//
// Guest pieces (default.xex
// 0.0.4.8, own analysis):
//   sub_824FFA48  the front end's scene switch (header, scene type, force): unless the type is the one
//                 applied (header + 0xBC8) and force is 0, it picks the room by the byte table 0x82030988
//                 and asks for it with sub_824D9828. Types 2, 9 and 10 (the paint colours, vinyl placement,
//                 the decal editor's layer strip) take the folder name `liveryenv`, the 0x104-byte string
//                 CForzaCommandLineParameters + 0x1429 (the object from sub_8237CFD8, static 0x82DC4570;
//                 its constructor sub_823EA4A0 writes "Homespace13" there, 0x8200F468). The upgrade shop
//                 has its own name (`upgradesenv`, + 0x1325) and is left alone.
//   sub_824D9828  (front end [0x82DC3828], 0, folder, 0, 0): a room load request. Its manager
//                 ([[front end + 0x990]] + 0x1C) compares the folder with the loaded one (a std::string at
//                 manager + 0xC: 16 bytes inline or a pointer, size + 0x1C, capacity + 0x20) in
//                 sub_824D82C8: the same name does nothing; another unloads the room and loads the new one
//                 - the path every walk from the career home into the paint room takes.
//   The player's homespace folder: [0x82DC3828] + 0x326 (sub_8251BA08's game-mode struct + 0x316).
//   The paint screens' inputs (vtable slot 9; r3 the screen, r4 the input), run every frame the screen has
//                 the controller: CLiveryColorSelect sub_82541110 (every colour page, the window tint),
//                 CLiveryLayerSelect sub_825414B0 (the layer strip; scene type 11 is the 2D vinyl group
//                 canvas, no car), CLiveryLayerPosition sub_82530BE8 (vinyl placement), CPopupColorSliders
//                 sub_825ABED8 (COLOR FINE TUNE), CPaintMenu sub_825A46C0 (PAINT CAR).
//   LT (menu action 0x72, read by sub_822D0AC8(input, 8, action, consume)): none of those screens reads it;
//                 their shared tail sub_8252F1A0 reads it without consuming it and opens the Message Center
//                 (scene 0x73, CMessageCenter, sub_8251C030) only when sub_8252B868's checks of the online
//                 state pass. Taken here with consume first, so LT is the room list's on these screens.
//   The help bar: the screen's vtable +0xB0 gives it; sub_8263F978(bar, kind, TRef* label) adds an item
//                 (kind 6 = LT, UI4/LTrigger_F3, table 0x82D6EEA8), sub_82675388(source, index) erases one,
//                 the list part at bar + 0x6C redraws through its vtable +0x28 (game\extreme_camera.cpp).
//                 The paint scenes have seven button places (501_c_liv_color, 506_c_liv_layer_select,
//                 507_c_liv_position .fbf: HelpButton0-6), so the item goes on a bar with fewer than seven
//                 items (the layer strip's seven - A, B, X, Y, L, RT, START - leave no place: LT works there
//                 without its prompt).
//   The colour pages' bar builder: sub_8252D580(screen, 0) clears the bar (sub_8263DD70) and adds the
//                 game's items, then redraws it. It runs when the screen is built (vtable +0x14,
//                 sub_82538598), on LB / RB (sub_825309D8 / sub_82530AD8 from the input) and on every
//                 change of the highlighted swatch (the event slot +0x78, sub_825413A8, events 0x96 /
//                 0xC8; own analysis).
//   The room loader (the manager above; own analysis): sub_824D82C8 with
//                 another name unloads the room (sub_824C7270: + 4 the room, cleared, and the flags + 0x30,
//                 + 0x31, + 0x32), sets + 0x33 (a load pending) and queues the request; sub_824D8370 starts it
//                 (sub_824D4848: + 4 the new room, hidden - its vtable + 0x1C(1), + 0x20(0) -, the flags
//                 cleared, the name at + 0xC) and clears + 0x33. Its event handler sub_824C7380 (events of
//                 type 0xA for the loader's name): 0x10003 sets + 0x30; 0x10004 (posted by sub_8239C7E0 with
//                 the parts loaded, wanted and failed) sets + 0x31 once all are loaded and none failed, and
//                 shows the room (vtable + 0x1C(0), + 0x20(1)); 0x10005 (posted by sub_823703A8 once the
//                 scene's streaming checks round the camera pass, the bits 0x200 / 0x400 of its + 0x183C)
//                 sets + 0x32 when + 0x31 is set. The car's reflections are baked after that (the
//                 reflection environment bake of baseline capture 1984), so "ready" is + 0x31 and + 0x32,
//                 then the picture measured until it stops changing (renderer\exec\scene_hold.h).
//
// The change as the player sees it (their video showed the old room, then a grey
// void with the car flat-lit for about 0.6 s, the new room half loaded - walls
// missing, the car black with magenta reflections - and the new room popping in):
// the renderer takes the old room's last frame and holds it over the scene (the
// menus, the list and the button bar live over it) until the game's loader has the
// new room loaded and streamed and the live picture under the hold has stopped
// changing, then crossfades into the new room. Rooms rested on while one loads
// replace it (the loader drops the one in progress); only the last is shown.
#include "game/paint_room.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "app/path_text.h"
#include "app/room_dialog.h"
#include "game/guest_call.h"
#include "game/lt_gate.h"
#include "game/paint_room_rooms.h"




#define FM4_PAINT_ROOM_OWN_ROOMS "7 The Photo Studio"

REXCVAR_DEFINE_INT32(fm4_paint_room, 0, "FM4",
                     "The paint room's room, chosen with LT in the paint room: 0 The Spotlight (as on the "
                     "Xbox 360), 1 The Hangar, 2 The Warehouse, 3 TopGear Test Track, 4 TopGear Studio, 5 "
                     "Mountain Pass, 6 the player's own homespace," FM4_PAINT_ROOM_OWN_ROOMS " (each when installed)");
REXCVAR_DEFINE_INT32(fm4_paint_room_rooms, fm4::paint_room::kAllRooms, "FM4",
                     "The rooms the paint room's list offers, one bit per fm4_paint_room value; The "
                     "Spotlight is always offered, FM4ever's own rooms only when their packages are installed");

REX_EXTERN(__imp__sub_824FFA48);
REX_EXTERN(__imp__sub_82541110);
REX_EXTERN(__imp__sub_825414B0);
REX_EXTERN(__imp__sub_82530BE8);
REX_EXTERN(__imp__sub_825ABED8);
REX_EXTERN(__imp__sub_825A46C0);
REX_EXTERN(__imp__sub_8252D580);
REX_EXTERN(sub_8237CFD8);  // CForzaCommandLineParameters
REX_EXTERN(sub_824D9828);  // room load request (front end, 0, folder, 0, 0)
REX_EXTERN(sub_824B2350);  // the front end's header (CBackgroundMain), 0 when it is not the front scene
REX_EXTERN(sub_822D0AC8);  // a menu action read (input, context, action, consume)
REX_EXTERN(sub_8263F978);  // help bar: add an item (bar, kind, TRef* label)
REX_EXTERN(sub_82675388);  // CDynamicListDataSource: erase item (source, index)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;

constexpr uint32_t kFrontEnd = 0x82DC3828;
constexpr uint32_t kLoaders = 0x990, kManager = 0x1C;
constexpr uint32_t kLoadedName = 0xC, kNameSize = 0x1C, kNameCapacity = 0x20;
constexpr uint32_t kLoaderRoom = 0x4, kLoaderParts = 0x31, kLoaderStreamed = 0x32, kLoaderPending = 0x33;
constexpr uint32_t kHomespaceFolder = 0x326;  // front end + 0x10 + 0x316
constexpr uint32_t kLiveryEnv = 0x1429, kNameBytes = 0x104;
constexpr uint32_t kHeaderSceneType = 0xBC8;
constexpr uint32_t kMenus = 8, kActionLT = 0x72;
constexpr uint32_t kGetBar = 0xB0;
constexpr uint32_t kBarSource = 0x13C, kBarList = 0x6C, kListRefresh = 0x28;
constexpr uint32_t kSourceBegin = 0x18, kSourceEnd = 0x1C;
constexpr uint32_t kItemSize = 0x38, kItemKind = 8, kItemLabel = 0xC;
constexpr uint32_t kKindLT = 6;
constexpr uint32_t kBarPlaces = 7;
constexpr uint32_t kSceneTypeCanvas = 11;  // the 2D vinyl group canvas: no car, no room

using fm4::paint_room::kRoomCount;
using fm4::paint_room::kRooms;
using fm4::paint_room::kSpotlightFolder;

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

// Which of FM4ever's own rooms are installed (one bit per room index, paint_room_rooms.h): each one's package folder in
// the content store's packages (any case), looked at again at most every 2 s (the list opening, each paint entry), so
// an install or removal while the game runs counts. The same code on every platform (std::filesystem).
std::mutex g_installed_mutex;
std::filesystem::path g_content;
std::chrono::steady_clock::time_point g_installed_checked{};
uint32_t g_installed = 0;

uint32_t InstalledRooms() {
  std::lock_guard lock(g_installed_mutex);
  const auto now = std::chrono::steady_clock::now();
  if (g_installed_checked != std::chrono::steady_clock::time_point{} &&
      now - g_installed_checked < std::chrono::seconds(2)) {
    return g_installed;
  }
  g_installed_checked = now;
  g_installed = 0;
  std::error_code ec;
  if (g_content.empty()) return 0;
  for (std::filesystem::directory_iterator it(g_content, ec), end; !ec && it != end; it.increment(ec)) {
    std::string name = fm4::PathText(it->path().filename());
    for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (int room = 0; room < kRoomCount; ++room) {
      if (kRooms[room].package && name == kRooms[room].package && it->is_directory(ec)) g_installed |= 1u << room;
    }
  }
  return g_installed;
}

bool Offers(int room) {
  return fm4::paint_room::OfferedRoom(room, REXCVAR_GET(fm4_paint_room_rooms),
                                      fm4::paint_room::Packaged(room) ? InstalledRooms() : 0u);
}

// The list's requests, carried out on the game's thread.
enum class Request { kNone, kPreview, kKeep, kCancel };
std::mutex g_mutex;
Request g_request = Request::kNone;
int g_request_room = 0;
std::atomic<bool> g_list_open{false};
std::atomic<bool> g_list_closed{false};  // closed since the last paint-screen frame
fm4::LtGate g_lt_gate;                   // LT held through the list's A / B opens nothing (game thread)
// What the paint room showed when the list opened (game thread).
std::string g_opened_with;
uint32_t g_label = 0;  // the bar item's text, one reference kept for good (game thread)

std::string GuestString(const uint8_t* base, uint32_t address, uint32_t max) {
  std::string s;
  for (uint32_t i = 0; i < max && base[address + i]; ++i) s.push_back(char(base[address + i]));
  return s;
}

// The room loaded now (the manager's std::string), or "" when there is none to read.
std::string LoadedRoom(const uint8_t* base) {
  const uint32_t front = Load32(base, kFrontEnd);
  if (!Plausible(front)) return {};
  const uint32_t loaders = Load32(base, front + kLoaders);
  if (!Plausible(loaders)) return {};
  const uint32_t loader = Load32(base, loaders);
  if (!Plausible(loader)) return {};
  const uint32_t manager = Load32(base, loader + kManager);
  if (!Plausible(manager)) return {};
  const uint32_t size = Load32(base, manager + kNameSize), capacity = Load32(base, manager + kNameCapacity);
  if (size == 0 || size > 0x100 || capacity < size) return {};
  const uint32_t text = capacity >= 0x10 ? Load32(base, manager + kLoadedName) : manager + kLoadedName;
  if (!Plausible(text & ~3u)) return {};
  return GuestString(base, text, size);
}

// The folder of room `room` ("" when it cannot be read: the player's homespace before a profile).
std::string FolderOf(const uint8_t* base, int room) {
  if (room <= 0 || room >= kRoomCount) return kSpotlightFolder;
  if (kRooms[room].folder) return kRooms[room].folder;
  const uint32_t front = Load32(base, kFrontEnd);
  if (!Plausible(front)) return {};
  return GuestString(base, front + kHomespaceFolder, 0x40);
}

// Writes `folder` into liveryenv when it differs (so The Spotlight, never changed, writes nothing).
void SetLiveryEnv(Guest& g, const std::string& folder) {
  if (folder.empty() || folder.size() >= kNameBytes) return;
  const uint32_t params = g.Call(sub_8237CFD8, {});
  if (!Plausible(params)) return;
  uint8_t* base = g.base();
  if (GuestString(base, params + kLiveryEnv, kNameBytes) == folder) return;
  std::memcpy(base + params + kLiveryEnv, folder.data(), folder.size());
  base[params + kLiveryEnv + folder.size()] = 0;
}

// Asks the front end for room `folder` now (the loader does nothing when it is the one loaded).
void LoadRoom(Guest& g, const std::string& folder) {
  if (folder.empty() || folder.size() >= kNameBytes) return;
  const uint32_t front = Load32(g.base(), kFrontEnd);
  if (!Plausible(front)) return;
  const uint32_t text = g.Alloc(uint32_t(folder.size()) + 1);
  std::memcpy(g.base() + text, folder.data(), folder.size());
  g.base()[text + folder.size()] = 0;
  g.Call(sub_824D9828, {front, 0, text, 0, 0});
  g.Reset();
}

int KeptRoom() {
  const int room = REXCVAR_GET(fm4_paint_room);
  return Offers(room) ? room : 0;
}

// The room loader's state (see the header comment).
struct LoaderState {
  std::string name;   // the room loaded or loading ("" when none or unreadable)
  bool room = false;  // a room object (loaded or loading)
  bool parts = false, streamed = false, pending = false;
};
LoaderState ReadLoader(const uint8_t* base) {
  LoaderState s;
  s.name = LoadedRoom(base);
  const uint32_t front = Load32(base, kFrontEnd);
  if (!Plausible(front)) return s;
  const uint32_t loaders = Load32(base, front + kLoaders);
  if (!Plausible(loaders)) return s;
  const uint32_t loader = Load32(base, loaders);
  if (!Plausible(loader)) return s;
  const uint32_t manager = Load32(base, loader + kManager);
  if (!Plausible(manager)) return s;
  s.room = Load32(base, manager + kLoaderRoom) != 0;
  s.parts = base[manager + kLoaderParts] != 0;
  s.streamed = base[manager + kLoaderStreamed] != 0;
  s.pending = base[manager + kLoaderPending] != 0;
  return s;
}

bool SameFolder(const std::string& a, const std::string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

// The change of room (game thread; the renderer's side through the atomics below).
using Clock = std::chrono::steady_clock;
constexpr float kFadeSeconds = 0.35f;              // the crossfade into the new room
// Counted in frames the renderer draws, not in time: the game can stall for seconds in
// a change (the first change of a session, 1.3 s, then 3.6 s with no frame at all),
// and a stall is neither the paint screens left nor a renderer without a picture.
constexpr uint32_t kAliveFrames = 45;     // frames drawn with no paint-screen frame: the hold lapses
constexpr uint32_t kPrepareFrames = 120;  // ... the renderer stops keeping its textures ready
constexpr uint32_t kNoPictureFrames = 8;  // frames drawn with the hold asked and no picture: go on without
constexpr uint32_t kNoPicturePolls = 120; // no frame reported at all (the hold not drawn): go on without
// The change's own clock (Tick): a stall of the game between two paint-screen frames counts as kStallStep.
constexpr auto kStallStep = std::chrono::milliseconds(100);
constexpr auto kStreamWait = std::chrono::milliseconds(1000);  // + 0x32 not set after + 0x31: go on
constexpr auto kLoadLimit = std::chrono::seconds(8);
constexpr auto kSettleLimit = std::chrono::milliseconds(2000);
constexpr auto kStaleWall = std::chrono::seconds(10);  // no paint screen polled and no frame counted
// Settled: kStableFrames measurements in a row whose cells moved less than kStep from the frame before
// and less than kDrift from kDriftFrames before (a slow exposure change counts as moving).
constexpr int kStableFrames = 8, kDriftFrames = 8;
constexpr float kStep = 0.006f, kDrift = 0.015f;

std::atomic<bool> g_hold{false}, g_measure{false};
std::atomic<uint32_t> g_frames_since_poll{1000};  // frames the renderer decided since the last paint frame
std::atomic<uint32_t> g_pictures{0};
std::atomic<uint32_t> g_decided{0};  // frames the renderer decided (its once-a-frame reports)
std::mutex g_cells_mutex;
std::deque<std::array<float, 48>> g_cells;  // measurements not read yet

enum class Phase { kIdle, kPicture, kLoad, kSettle, kFade };
struct Change {
  Phase phase = Phase::kIdle;
  std::string want;     // the room to end on
  std::string loading;  // asked of the loader
  // On the change's own clock (Tick), and in wall time for the log.
  Clock::time_point active{}, began{}, phase_at{}, parts_at{};
  Clock::time_point last_wall{}, began_wall{};
  uint32_t pictures_before = 0, decided_before = 0, polls_in_phase = 0;
  bool held = false, parts_seen = false, streamed_seen = false;
  int stable = 0;
  uint32_t measured = 0;
  float last_step = 0.0f, last_drift = 0.0f;
  std::deque<std::array<float, 48>> history;
} g_change;

const char* PhaseName(Phase p) {
  switch (p) {
    case Phase::kIdle: return "idle";
    case Phase::kPicture: return "taking the picture";
    case Phase::kLoad: return "loading";
    case Phase::kSettle: return "settling";
    case Phase::kFade: return "fading in";
  }
  return "?";
}

double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// The change's clock now: wall time, with a stall of the game between two paint frames counting as at
// most kStallStep (its limits then mean time the player saw the game run).
Clock::time_point Tick(Change& c, Clock::time_point wall) {
  if (c.last_wall != Clock::time_point{}) {
    c.active += std::min<Clock::duration>(wall - c.last_wall, kStallStep);
  }
  c.last_wall = wall;
  return c.active;
}

void ClearCells() {
  std::lock_guard lock(g_cells_mutex);
  g_cells.clear();
}

// The new room is ready to be shown: the hold is let go (the renderer fades it out).
void Release(Clock::time_point now, const char* why) {
  Change& c = g_change;
  g_measure = false;
  g_hold = false;
  REXLOG_INFO("[paint room] {} shown after {:.0f} ms ({}; {} measurements, last step {:.4f}, drift {:.4f}); "
              "fading in over {:.0f} ms",
              c.loading, Ms(c.last_wall - c.began_wall), why, c.measured, c.last_step, c.last_drift,
              kFadeSeconds * 1000.0f);
  c.phase = Phase::kFade;
  c.phase_at = now;
}

void BeginLoad(Guest& g, Clock::time_point now) {
  Change& c = g_change;
  LoadRoom(g, c.want);
  c.loading = c.want;
  c.phase = Phase::kLoad;
  c.phase_at = now;
  c.polls_in_phase = 0;
  c.parts_seen = c.streamed_seen = false;
  c.stable = 0;
  c.measured = 0;
  c.history.clear();
  g_measure = false;
}

// A room asked for (the list's preview, keep or back).
void ChangeTo(Guest& g, const std::string& folder) {
  if (folder.empty()) return;
  Change& c = g_change;
  const auto wall = Clock::now();
  const auto now = Tick(c, wall);
  c.want = folder;
  switch (c.phase) {
    case Phase::kIdle:
    case Phase::kFade: {
      const LoaderState s = ReadLoader(g.base());
      if (SameFolder(s.name, folder) && !s.pending) return;  // shown already (or fading in)
      c.began = now;
      c.began_wall = wall;
      c.pictures_before = g_pictures.load(std::memory_order_relaxed);
      c.decided_before = g_decided.load(std::memory_order_relaxed);
      c.polls_in_phase = 0;
      c.phase = Phase::kPicture;
      c.phase_at = now;
      g_frames_since_poll.store(0, std::memory_order_relaxed);
      g_hold = true;
      REXLOG_INFO("[paint room] {} -> {}: the scene held", s.name, folder);
      break;
    }
    case Phase::kPicture:
      break;  // loads once the picture is held
    case Phase::kLoad:
    case Phase::kSettle:
      if (!SameFolder(folder, c.loading)) {
        // The one in progress is dropped by the loader (it unloads what it has).
        REXLOG_INFO("[paint room] {} instead of {} ({} ms in)", folder, c.loading, int(Ms(wall - c.began_wall)));
        BeginLoad(g, now);
      }
      break;
  }
}

// Every paint-screen frame: the change goes on.
void PollChange(Guest& g) {
  Change& c = g_change;
  // The frames the renderer drew since the last paint frame (the hold stays while they are few).
  const uint32_t gap = g_frames_since_poll.exchange(0, std::memory_order_relaxed);
  const auto wall = Clock::now();
  const auto last_wall = c.last_wall;
  if (c.phase == Phase::kIdle) {
    c.last_wall = wall;
    return;
  }
  // The paint screens were left mid-change: the game drew frames without them (the hold has lapsed),
  // or nothing was heard for long. A stall of the game (no frames drawn) is not that.
  if (gap > kAliveFrames || wall - last_wall > kStaleWall) {
    REXLOG_INFO("[paint room] the change to {} dropped while {} (the paint screens were left: {} frames "
                "drawn without them)",
                c.want, PhaseName(c.phase), gap);
    g_hold = false;
    g_measure = false;
    c.phase = Phase::kIdle;
    c.last_wall = wall;
    return;
  }
  const auto now = Tick(c, wall);
  ++c.polls_in_phase;
  switch (c.phase) {
    case Phase::kIdle:
      break;
    case Phase::kPicture: {
      // The renderer's picture: once it has drawn a frame with the hold asked, it is taken. No picture
      // after kNoPictureFrames frames (or no frame reported at all): the change goes on in view.
      c.held = g_pictures.load(std::memory_order_relaxed) != c.pictures_before;
      const uint32_t decided = g_decided.load(std::memory_order_relaxed) - c.decided_before;
      if (c.held || decided > kNoPictureFrames || (decided == 0 && c.polls_in_phase > kNoPicturePolls)) {
        if (!c.held) {
          REXLOG_WARN("[paint room] no held picture from the renderer ({} frames drawn): the room changes in "
                      "view",
                      decided);
        }
        BeginLoad(g, now);
      }
      break;
    }
    case Phase::kLoad: {
      const LoaderState s = ReadLoader(g.base());
      const bool ours = SameFolder(s.name, c.loading) && !s.pending && s.room;
      if (ours && s.parts && !c.parts_seen) {
        c.parts_seen = true;
        c.parts_at = now;
        REXLOG_INFO("[paint room] {}: loaded at {:.0f} ms", c.loading, Ms(now - c.began));
      }
      if (ours && s.parts && s.streamed && !c.streamed_seen) {
        c.streamed_seen = true;
        REXLOG_INFO("[paint room] {}: streamed at {:.0f} ms", c.loading, Ms(now - c.began));
      }
      if (ours && s.parts && (s.streamed || now - c.parts_at > kStreamWait)) {
        if (!c.held) {
          Release(now, "loaded, no picture held");
          break;
        }
        c.phase = Phase::kSettle;
        c.phase_at = now;
        ClearCells();
        g_measure = true;
      } else if (now - c.phase_at > kLoadLimit) {
        Release(now, "not loaded after 8 s");
      }
      break;
    }
    case Phase::kSettle: {
      const LoaderState s = ReadLoader(g.base());
      if (!(SameFolder(s.name, c.loading) && !s.pending && s.room && s.parts)) {
        c.phase = Phase::kLoad;  // the game changed the room under it
        c.phase_at = now;
        g_measure = false;
        break;
      }
      std::deque<std::array<float, 48>> cells;
      {
        std::lock_guard lock(g_cells_mutex);
        cells.swap(g_cells);
      }
      auto diff = [](const std::array<float, 48>& a, const std::array<float, 48>& b) {
        float d = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) d = std::max(d, std::abs(a[i] - b[i]));
        return d;
      };
      for (const auto& m : cells) {
        ++c.measured;
        if (!c.history.empty()) {
          c.last_step = diff(m, c.history.back());
          const bool drift_known = c.history.size() >= size_t(kDriftFrames);
          c.last_drift = drift_known ? diff(m, c.history[c.history.size() - kDriftFrames]) : 0.0f;
          c.stable = c.last_step < kStep && (!drift_known || c.last_drift < kDrift) ? c.stable + 1 : 0;
        }
        c.history.push_back(m);
        while (c.history.size() > size_t(kDriftFrames) + 1) c.history.pop_front();
      }
      if (c.stable >= kStableFrames && c.history.size() > size_t(kDriftFrames)) {
        Release(now, "settled");
      } else if (now - c.phase_at > kSettleLimit) {
        Release(now, "still changing after 2 s");
      }
      break;
    }
    case Phase::kFade:
      if (now - c.phase_at > std::chrono::duration<float>(kFadeSeconds + 0.1f)) c.phase = Phase::kIdle;
      break;
  }
}

void CarryOut(Guest& g) {
  Request request;
  int room;
  {
    std::lock_guard lock(g_mutex);
    request = g_request;
    room = g_request_room;
    g_request = Request::kNone;
  }
  if (request == Request::kNone) return;
  if (request == Request::kCancel) {
    SetLiveryEnv(g, FolderOf(g.base(), KeptRoom()));
    REXLOG_INFO("[paint room] list left: back to {}", g_opened_with);
    ChangeTo(g, g_opened_with);
    return;
  }
  const std::string folder = FolderOf(g.base(), room);
  if (folder.empty()) return;
  SetLiveryEnv(g, folder);
  REXLOG_INFO("[paint room] {} {} ({})", request == Request::kKeep ? "kept" : "showing", kRooms[room].label, folder);
  ChangeTo(g, folder);
}

// FM4ever's LT item's index in the bar's list, -1 if none; `count` the bar's items.
int FindItem(const uint8_t* base, uint32_t source, uint32_t* count) {
  *count = 0;
  const uint32_t begin = Load32(base, source + kSourceBegin), end = Load32(base, source + kSourceEnd);
  if (!Plausible(begin) || end < begin || end - begin > 16 * kItemSize) return -1;
  *count = (end - begin) / kItemSize;
  for (uint32_t i = 0; i < *count; ++i) {
    const uint32_t item = begin + i * kItemSize;
    if (Load32(base, item + kItemKind) == kKindLT && Load32(base, item + kItemLabel) == g_label) return int(i);
  }
  return -1;
}

// Whether the screen's bar carries LT ROOM.
bool HasBarItem(Guest& g, uint32_t screen) {
  if (!g_label || !Plausible(screen)) return false;
  const uint32_t bar = g.CallVirtual(screen, kGetBar, {screen});
  if (!Plausible(bar)) return false;
  const uint32_t source = Load32(g.base(), bar + kBarSource);
  if (!Plausible(source)) return false;
  uint32_t count = 0;
  return FindItem(g.base(), source, &count) >= 0;
}

// Puts LT ROOM on the screen's bar or takes it off.
void BarItem(Guest& g, uint32_t screen, bool want) {
  uint8_t* base = g.base();
  const uint32_t bar = g.CallVirtual(screen, kGetBar, {screen});
  if (!Plausible(bar)) return;
  const uint32_t source = Load32(base, bar + kBarSource);
  if (!Plausible(source)) return;
  if (want && !g_label) g_label = g.String("ROOM");
  if (!g_label) return;
  uint32_t count = 0;
  const int index = FindItem(base, source, &count);
  if (want == (index >= 0)) return;
  if (want && count >= kBarPlaces) return;  // no place left on the scene's bar
  if (want) {
    g.Call(sub_8263F978, {bar, kKindLT, g.Slot(g_label)});  // the item takes its own reference
  } else {
    g.Call(sub_82675388, {source, uint32_t(index)});
  }
  g.Reset();
  g.CallVirtual(bar + kBarList, kListRefresh, {bar + kBarList});
}

// A paint screen has the controller this frame (before the game's own
// input). `with_car`: the car is on show there, so LT ROOM is offered (-
// PAINT CAR's surface list has no car); the others only carry a change on.
void OnPaintInput(PPCContext& ctx, uint8_t* base, const char* screen_name, bool with_car) {
  const uint32_t screen = ctx.r3.u32, input = ctx.r4.u32;
  if (!Plausible(screen)) return;
  Guest g(ctx, base);
  CarryOut(g);
  PollChange(g);
  if (!with_car || g_list_open.load()) return;
  if (g_list_closed.exchange(false)) g_lt_gate.Closed();
  const uint32_t front = Load32(base, kFrontEnd);
  const uint32_t header = Plausible(front) ? g.Call(sub_824B2350, {front}) : 0;
  const bool canvas = Plausible(header) && Load32(base, header + kHeaderSceneType) == kSceneTypeCanvas;
  BarItem(g, screen, !canvas);
  // LT opens the list only once it was let go since the list closed (game\lt_gate.h); while the
  // gate waits, LT is still consumed.
  fm4::host_input::PadState pads;
  const bool held = fm4::host_input::ReadPads(&pads) && pads.left_trigger > fm4::kLtGateHeld;
  const bool pressed = !canvas && Plausible(input) && g.Call(sub_822D0AC8, {input, kMenus, kActionLT, 1});
  if (!g_lt_gate.Update(held, pressed)) return;
  g_opened_with = LoadedRoom(base);
  if (g_opened_with.empty()) g_opened_with = FolderOf(base, KeptRoom());
  REXLOG_INFO("[paint room] LT on the {}: the room list opens (showing {}, kept {})", screen_name, g_opened_with,
              kRooms[KeptRoom()].label);
  g_list_open = true;
  fm4::room_dialog::Open(KeptRoom());
}

}  // namespace

// The scene switch: the paint room's types take the kept room's folder.
REX_HOOK_RAW(sub_824FFA48) {
  const uint32_t type = ctx.r4.u32;
  if (type == 2 || type == 9 || type == 10) {
    Guest g(ctx, base);
    SetLiveryEnv(g, FolderOf(base, KeptRoom()));
  }
  __imp__sub_824FFA48(ctx, base);
}

REX_HOOK_RAW(sub_82541110) {
  OnPaintInput(ctx, base, "paint colours", true);
  __imp__sub_82541110(ctx, base);
}
// The colour pages' bar rebuilt: LT ROOM goes back on in the same call
// when the bar had it. Left to the next frame's input, the bar was drawn
// once without it after every swatch change, its prompts (laid out from
// the right) one place further right: the prompts jumped and doubled on
// every move (Shift+F10 seq-11259, frames 11348, 11401, ...).
REX_HOOK_RAW(sub_8252D580) {
  const uint32_t screen = ctx.r3.u32;
  Guest g(ctx, base);
  const bool had = HasBarItem(g, screen);
  g.Reset();
  __imp__sub_8252D580(ctx, base);
  if (had) BarItem(g, screen, true);
}

REX_HOOK_RAW(sub_825414B0) {
  OnPaintInput(ctx, base, "layer strip", true);
  __imp__sub_825414B0(ctx, base);
}
REX_HOOK_RAW(sub_82530BE8) {
  OnPaintInput(ctx, base, "vinyl placement", true);
  __imp__sub_82530BE8(ctx, base);
}
REX_HOOK_RAW(sub_825ABED8) {
  OnPaintInput(ctx, base, "colour fine tune", true);
  __imp__sub_825ABED8(ctx, base);
}
// PAINT CAR's surface list (BODY, HOOD, MIRRORS, WING, RIMS): no car on show, no LT ROOM.
REX_HOOK_RAW(sub_825A46C0) {
  OnPaintInput(ctx, base, "paint car list", false);
  __imp__sub_825A46C0(ctx, base);
}

namespace fm4::paint_room {

void Initialize(const std::filesystem::path& content_packages) {
  {
    std::lock_guard lock(g_installed_mutex);
    g_content = content_packages;
    g_installed_checked = {};
  }
  const uint32_t installed = InstalledRooms();
  for (int room = 0; room < kRoomCount; ++room) {
    if (!kRooms[room].package) continue;
    REXLOG_INFO("[paint room] {} {}", kRooms[room].label,
                (installed >> room) & 1u ? "offered: its package is installed" : "not offered: its package is not installed");
  }
}

std::vector<Entry> Offered() {
  std::vector<Entry> out;
  // MY HOMESPACE last (kDisplayOrder); each row keeps its saved index, which the list previews and keeps.
  const Rows rows = OfferedRows(REXCVAR_GET(fm4_paint_room_rooms), InstalledRooms());
  for (int i = 0; i < rows.count; ++i) out.push_back({rows.room[i], kRooms[rows.room[i]].label});
  return out;
}

int Kept() { return KeptRoom(); }

void Preview(int room) {
  std::lock_guard lock(g_mutex);
  g_request = Request::kPreview;
  g_request_room = room;
}

void Keep(int room) {
  std::lock_guard lock(g_mutex);
  g_request = Request::kKeep;
  g_request_room = room;
}

void Cancel() {
  std::lock_guard lock(g_mutex);
  g_request = Request::kCancel;
}

void ListClosed() {
  g_list_closed = true;
  g_list_open = false;
}

HoldRequest SceneHold() {
  HoldRequest r;
  // Asked once per frame drawn: the frames since the last paint-screen frame.
  const uint32_t frames = g_frames_since_poll.fetch_add(1, std::memory_order_relaxed);
  r.hold = g_hold.load(std::memory_order_relaxed) && frames <= kAliveFrames;
  r.measure = r.hold && g_measure.load(std::memory_order_relaxed);
  r.fade_seconds = kFadeSeconds;
  r.prepare = frames <= kPrepareFrames;
  return r;
}

void OnSceneHold(uint32_t pictures, const float* cells) {
  g_pictures.store(pictures, std::memory_order_relaxed);
  if (!cells) g_decided.fetch_add(1, std::memory_order_relaxed);
  if (!cells || !g_measure.load(std::memory_order_relaxed)) return;
  std::array<float, 48> m;
  std::memcpy(m.data(), cells, sizeof(float) * m.size());
  std::lock_guard lock(g_cells_mutex);
  g_cells.push_back(m);
  while (g_cells.size() > 32) g_cells.pop_front();
}

}  // namespace fm4::paint_room
