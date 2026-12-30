// The driver view (driver_view.h): the cockpit view without the steering wheel and hands, the eye closer to the gauges.
//
// The game (default.xex 0.0.4.8, from static analysis and logged runs):
// - The camera button: sub_826DB940 (a race's input) calls sub_82689528(camera manager, 1), which goes to the next of the
//   five driving cameras (type at manager + 8, camera object at + 0xC; the cockpit is type 2), or does nothing under a
//   race rule with a forced camera. The profile keeps the type.
// - A replay's camera button (X): the replay controls' input sub_82658490 calls the same function with the manager's camera
//   group (byte + 4), which goes round inside that group: 1 the GAME CAMERAS, a race's five; 2 the REPLAY CAMERAS, the start
//   of every replay; 4 to 7 the car's. The controls' CAMERA TYPE (sub_82657C30) sets the group and calls it too. Neither
//   writes the profile. VIEW REPLAY after a race goes on with the race's manager and cameras: only the world's mode changes
//   (sub_826DEF58), to 4. Another car (sub_82689408) keeps the camera, but only the cars with a cockpit loaded (car + 0x3070)
//   keep the cockpit one: a full grid has it for the player's car alone, the others go to the chase camera. A split screen
//   race has no replay.
// - A paused replay does not update its camera: only a switch to another camera or car does, once.
// - The cockpit camera: its update sub_8268CF90 takes the eye (camera + 0xA0, car space: x right, y up, z forward), puts it
//   in the world through the car's mount ([camera + 0x14], vtable + 0x20) at + 0xC0 and the point looked at at + 0xD0. The
//   look's angle is at + 0xE8; past 45 degrees the car itself is not drawn.
// - The sync passes "in cockpit" to the presentation camera, and it reaches every view of the frame as the byte
//   view + 0x218: the main view and the car's own shadow map.
// - A car's playback into a view (sub_82312F60) draws command lists by number (sub_8230FF80). The part `steering_wheel`
//   has lists of its own, 0x15 and 0x16 (table at 0x82D93278). The hands are drawn by sub_828FF098.
// - A part's meshes: the vector at part + 0x2C / + 0x30; a mesh has its level of detail at + 0x20 and its D3DIndexBuffer at
//   + 0x60 (address at + 0x18, bytes at + 0x1C). A cockpit's interior is level 0 only.
//
// The view:
// - One more press in the cockpit view turns it on; the next goes where the press after the cockpit goes. The game still
//   sees and saves the cockpit camera. The choice is kept in the player's settings file, for the next races and sessions;
//   a split screen's is not.
// - A replay's camera button has the same stop, on the car the replay follows. Its choice is the replay's alone: every replay
//   starts in the game's cameras, and nothing of it is kept. The benchmark's replay has no driver view.
// - The eye is the car's own (driver_view_table.inc). A view taller or flatter than the game's tilts a little, so that its
//   lower edge stays where the car's gauges and the end of its column want it (Tilt in driver_view_rules.h).
// - Its views carry 2 in the in-cockpit byte, so the wheel and the hands are left out per view, their shadow with them, and
//   the other player's half of a split screen is not touched.
// - The column's own pieces (driver_view_rules.h) are written out of the interior's index buffers while the view is
//   drawn, and put back when the car is drawn without it: the same model is the cabin seen through the windows from
//   outside. Every write first checks that the bytes are the ones this code knows, so a freed or reloaded car is never
//   touched.
// - The race's HUD is the game's, as in the cockpit view.
#include "game/driver_view.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/user_settings.h"
#include "game/aspect.h"
#include "game/benchmark.h"
#include "game/camera_cuts.h"
#include "game/driver_view_rules.h"
#include "game/guest_call.h"
#include "gpu/render_rate.h"

REXCVAR_DEFINE_BOOL(fm4_driver_view, true, "FM4",
                    "The driver view: the camera button's second cockpit view, without the steering wheel and hands and "
                    "closer to the gauges, for the cars that have it (false: the button as in the game)");
REXCVAR_DEFINE_BOOL(fm4_driver_view_chosen, false, "FM4",
                    "The cockpit view last picked with the camera button was the driver view (written by the game)");

REX_EXTERN(__imp__sub_82689528);  // the next camera (camera manager, by the player)
REX_EXTERN(__imp__sub_82690960);  // a camera manager's set-up
REX_EXTERN(__imp__sub_826DEF58);  // the world's mode set (world, mode, -)
REX_EXTERN(__imp__sub_8268CF90);  // the cockpit camera's update (camera, f1 = dt)
REX_EXTERN(__imp__sub_8230FF80);  // a car's command list (presentation, device, view type, list, level of detail)
REX_EXTERN(__imp__sub_828FF098);  // the driver's hands (car model, view)
REX_EXTERN(__imp__sub_82312950);  // a car model's part count (model) -> count
REX_EXTERN(__imp__sub_82312888);  // a car model's part by index (model, index) -> part

namespace fm4::driver_view {
namespace {

using guest::Load32;

constexpr uint32_t kButtonReturn = 0x826DBBB4;  // the race input's call of sub_82689528
constexpr uint32_t kReplayButtonReturn = 0x826586AC;  // the replay controls' camera button
constexpr uint32_t kReplayListReturn = 0x82657D88;    // and their list of camera groups
constexpr uint32_t kManagerType = 0x8, kManagerCamera = 0xC, kManagerCockpit = 0x10 + 4 * 2;
constexpr uint32_t kManagerFov = 0x100;  // the active camera's vertical field of view, radians, as last synced
constexpr uint32_t kCockpitType = 2;
constexpr uint32_t kWorldMode = 0x174;
constexpr uint32_t kRaceSettings = 0x82DC383C;      // -> the race's rules at + 0x1BC
constexpr uint32_t kForcedCamera = 0x1BC + 0x279;   // u8: the rule's camera, 0 none
constexpr uint32_t kGameObject = 0x82DC3828, kGameMode = 0x10, kSplitScreen = 7;
constexpr uint32_t kCameraCar = 0x10, kCarId = 0x2E00;  // the camera's CCar, its Data_Car.Id
constexpr uint32_t kCameraMount = 0x14, kMountToWorld = 0x20;
constexpr uint32_t kCameraUpdate = 0xC, kCameraGetFov = 0x1C;  // vtable: update (camera, -, 0, f1 = dt), field of view -> f1
constexpr uint32_t kCameraFovAdded = 0x70;                     // what the camera physics add to it (speed), radians
constexpr uint32_t kSwitchUpdate = 0x826879F0, kCarUpdate = 0x826894B8;  // the updates in a switch of camera and of car
constexpr uint32_t kCameraEye = 0xC0, kCameraLookAt = 0xD0, kCameraYaw = 0xE8;
constexpr float kYawInside = 0.7853982f;
constexpr uint32_t kViewInCockpit = 0x218, kDriverFlag = 2;
constexpr uint32_t kPresentationModel = 0x1588, kPresentationFocus = 0x6F8;
constexpr uint32_t kWheelLists[2] = {0x15, 0x16};
constexpr uint32_t kPartName = 0x4, kPartMeshes = 0x2C;
constexpr uint32_t kMeshLevel = 0x20, kMeshIndexBuffer = 0x60, kMeshIndices = 0x64;
constexpr uint32_t kBufferAddress = 0x18, kBufferBytes = 0x1C;
constexpr uint32_t kSettleFrames = 3;  // render frames between another view of the car and a write

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u; }

float LoadF(const uint8_t* base, uint32_t a) {
  const uint32_t v = Load32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  guest::Store32(base, a, v);
}

// ---------------------------------------------------------------------------------------------------- the state

std::mutex g_mutex;
Choices g_choices;                 // the cameras whose driver view is on, under g_mutex
std::atomic<bool> g_any{false};    // some camera is on: the other hooks' quick way out
std::atomic<bool> g_chosen{false};  // the player's last choice (Chosen)
std::once_flag g_kept_read;

bool Enabled() { return REXCVAR_GET(fm4_driver_view); }

bool SplitScreen(const uint8_t* base) {
  const uint32_t game = Load32(base, kGameObject);
  return Plausible(game) && Load32(base, game + kGameMode) == kSplitScreen;
}

bool CameraForced(const uint8_t* base) {
  const uint32_t settings = Load32(base, kRaceSettings);
  return !Plausible(settings) || base[settings + kForcedCamera] != 0;
}

// The Data_Car.Id of the car a cockpit camera is in now, 0 = none.
uint32_t CarOf(const uint8_t* base, uint32_t camera) {
  const uint32_t car = Load32(base, camera + kCameraCar);
  return Plausible(car) ? Load32(base, car + kCarId) : 0;
}

void Set(Place place, uint32_t camera, uint32_t manager, bool on) {
  std::lock_guard lock(g_mutex);
  g_choices.Set(place, camera, manager, on);
  g_any.store(g_choices.Any(), std::memory_order_release);
}

void Start(uint32_t camera, uint32_t manager, bool race) {
  std::lock_guard lock(g_mutex);
  g_choices.Start(camera, manager, race);
  g_any.store(g_choices.Any(), std::memory_order_release);
}

void OpenReplay() {
  std::lock_guard lock(g_mutex);
  g_choices.OpenReplay();
  g_any.store(g_choices.Any(), std::memory_order_release);
}

bool IsOn(Place place, uint32_t camera) {
  if (!g_any.load(std::memory_order_acquire)) return false;
  std::lock_guard lock(g_mutex);
  return g_choices.On(place, camera);
}

uint32_t ManagerOf(Place place, uint32_t camera) {
  std::lock_guard lock(g_mutex);
  return g_choices.Manager(place, camera);
}

// What the camera button last picked, kept in the settings file; not a split screen's, whose races start in the game's own.
bool Chosen() {
  std::call_once(g_kept_read, [] {
    if (REXCVAR_GET(fm4_driver_view_chosen)) g_chosen.store(true);
  });
  return g_chosen.load(std::memory_order_relaxed);
}
void Choose(const uint8_t* base, bool on) {
  if (SplitScreen(base) || Chosen() == on) return;
  g_chosen.store(on, std::memory_order_relaxed);
  settings::SaveValue("fm4_driver_view_chosen", on ? "true" : "false", true);
}

// A camera's own field of view, as the game puts it into the manager after the camera's update.
float CameraFov(const PPCContext& parent, uint8_t* base, uint32_t camera) {
  PPCContext c{};
  c.r13 = parent.r13;
  c.fpscr = parent.fpscr;
  c.r1.u32 = (parent.r1.u32 - 0x400) & ~0xFu;
  c.r3.u64 = camera;
  guest::ThreadRegisters keep(c);
  rex::runtime::ResolveIndirectFunction(Load32(base, Load32(base, camera) + kCameraGetFov))(c, base);
  return float(c.f1.f64) + LoadF(base, camera + kCameraFovAdded);
}

// The tangent of half the view's height: the manager's field of view (COCKPIT FOV and the widening at speed are in it),
// taller below 16:9 (game\aspect.h) except in split screen, whose halves keep their own shape: there the field of view is
// about half the game's, and the view tilts down to the gauges. 0 = keep the view level. In the update of a switch the
// manager still has the camera's before it (photo mode's, back from it), and a paused game stays on that update: `switched`
// takes the camera's own.
float HalfHeight(const PPCContext& ctx, uint8_t* base, uint32_t camera, bool switched) {
  const uint32_t manager = ManagerOf(PlaceOf(gpu::GameWorldMode()), camera);
  if (!manager) return 0.0f;
  const float fov = switched ? CameraFov(ctx, base, camera) : LoadF(base, manager + kManagerFov);
  if (!(fov > 0.2f && fov < 3.0f)) return 0.0f;
  return std::tan(fov * 0.5f) / (SplitScreen(base) ? 1.0f : std::min(aspect::Factor(), 1.0f));
}

// The car's row while the driver view shows from this cockpit camera now: the race's or the replay's choice, by where the
// game is (PlaceOf), and the car the camera is in.
const Row* Showing(const uint8_t* base, uint32_t camera) {
  if (!Enabled() || !g_any.load(std::memory_order_acquire)) return nullptr;
  const Place place = PlaceOf(gpu::GameWorldMode());
  std::lock_guard lock(g_mutex);
  return Shown(g_choices, place, camera, CarOf(base, camera));
}

// ------------------------------------------------------------------------------------- the column's pieces

struct Patch {
  uint32_t address = 0;  // the index buffer's bytes
  const IndexBuffer* buffer = nullptr;
  std::vector<uint8_t> original, without;
};
// One interior (render thread only): found once per car model, its bytes kept.
struct Interior {
  uint32_t model = 0;
  const Row* row = nullptr;
  std::vector<Patch> patches;
  bool out = false;            // the pieces are out of the game's memory now
  uint32_t shown = 0;          // render frame of the last driver view
  uint32_t other = 0;          // and of the last cockpit view with the wheel
  bool other_seen = false;
};
std::vector<Interior> g_interiors;
thread_local bool t_driver_view = false;  // the playback running on this thread is a driver view of its own car

std::string_view GuestName(const uint8_t* base, uint32_t s) {
  const uint32_t size = Load32(base, s + 0x10), capacity = Load32(base, s + 0x14);
  const uint32_t text = capacity >= 0x10 ? Load32(base, s) : s;
  if (size == 0 || size > 64 || capacity < size || !Plausible(text)) return {};
  return {reinterpret_cast<const char*>(base + text), size};
}

// The car's MediaName: the first string of the configuration its model is loaded with (game\wheel_fix.cpp).
std::string_view MediaName(const uint8_t* base, uint32_t model) {
  constexpr uint32_t kLoaderModel = 0x940, kLoaderConfig = 0x50;
  return model > kLoaderModel ? GuestName(base, model - kLoaderModel + kLoaderConfig) : std::string_view();
}

void FindInterior(PPCContext& ctx, uint8_t* base, Interior& interior) {
  const Row& row = *interior.row;
  const Table table = TableOf(row);
  guest::Guest g(ctx, base);
  const uint32_t count = g.Call(__imp__sub_82312950, {interior.model});
  for (uint32_t i = 0; i < count && i < 512; ++i) {
    const uint32_t part = g.Call(__imp__sub_82312888, {interior.model, i});
    if (!Plausible(part) || GuestName(base, part + kPartName) != "interior") continue;
    const uint32_t begin = Load32(base, part + kPartMeshes), end = Load32(base, part + kPartMeshes + 4);
    if (!Plausible(begin) || end <= begin || end - begin > 4 * 1024) continue;
    for (uint32_t m = begin; m < end; m += 4) {
      const uint32_t mesh = Load32(base, m);
      if (!Plausible(mesh) || Load32(base, mesh + kMeshLevel) != 0) continue;
      const uint32_t resource = Load32(base, mesh + kMeshIndexBuffer), indices = Load32(base, mesh + kMeshIndices);
      if (!Plausible(resource)) continue;
      const uint32_t address = Load32(base, resource + kBufferAddress);
      if (!Plausible(address) || Load32(base, resource + kBufferBytes) != indices * 4) continue;
      uint32_t hash = 0;
      for (uint32_t b = row.first_buffer; b < row.first_buffer + row.buffers; ++b) {
        const IndexBuffer& known = table.buffers[b];
        if (known.indices != indices || !Fits(known, table.ranges)) continue;
        if (!hash) hash = Hash(base + address, size_t(indices) * 4);
        if (known.hash != hash) continue;
        Patch p;
        p.address = address;
        p.buffer = &known;
        p.original.assign(base + address, base + address + size_t(indices) * 4);
        p.without = p.original;
        LeaveOut(p.without.data(), known, table.ranges);
        interior.patches.push_back(std::move(p));
        break;
      }
    }
  }
  REXLOG_INFO("[driver view] {} (car {}): {} of {} index buffers of the dash found", row.media, row.car_id,
              interior.patches.size(), row.buffers);
}

// Whether every buffer still holds the bytes this code last left there.
bool Holds(const uint8_t* base, const Interior& interior) {
  const Range* ranges = TableOf(*interior.row).ranges;
  for (const Patch& p : interior.patches) {
    const std::vector<uint8_t>& want = interior.out ? p.without : p.original;
    for (uint32_t i = 0; i < p.buffer->ranges; ++i) {
      const Range& r = ranges[p.buffer->first_range + i];
      if (std::memcmp(base + p.address + 4 * r.start, want.data() + 4 * size_t(r.start), 4 * size_t(r.count)) != 0) {
        return false;
      }
    }
  }
  return true;
}

void Write(uint8_t* base, Interior& interior, bool out) {
  const Range* ranges = TableOf(*interior.row).ranges;
  for (const Patch& p : interior.patches) {
    const std::vector<uint8_t>& bytes = out ? p.without : p.original;
    for (uint32_t i = 0; i < p.buffer->ranges; ++i) {
      const Range& r = ranges[p.buffer->first_range + i];
      std::memcpy(base + p.address + 4 * r.start, bytes.data() + 4 * size_t(r.start), 4 * size_t(r.count));
    }
  }
  interior.out = out;
}

// A car drawn in a driver view: its column's pieces out (at once; in split screen only once no other view has shown the
// same dash for a few frames, as both would share it).
void DrawnInDriverView(PPCContext& ctx, uint8_t* base, uint32_t model, const Row* row, uint32_t frame) {
  Interior* mine = nullptr;
  for (Interior& i : g_interiors) {
    if (i.model == model && i.row == row) mine = &i;
  }
  if (mine && !Holds(base, *mine)) {  // the car was loaded again, or its memory has another use: known no more
    g_interiors.erase(g_interiors.begin() + (mine - g_interiors.data()));
    mine = nullptr;
  }
  if (!mine) {
    if (g_interiors.size() >= 4) g_interiors.erase(g_interiors.begin());
    g_interiors.push_back({model, row, {}, false, frame, 0, false});
    mine = &g_interiors.back();
    FindInterior(ctx, base, *mine);
  }
  mine->shown = frame;
  if (mine->out || (mine->other_seen && SplitScreen(base) && frame - mine->other < kSettleFrames)) return;
  Write(base, *mine, true);
}

// The same car drawn in any other view: back in as soon as its driver view is over (the mirror and the reflections of a
// driver view's own frames are such views too), in split screen at once for another player's cockpit view of it.
void DrawnOtherwise(uint8_t* base, uint32_t model, bool in_cockpit, uint32_t frame) {
  for (size_t i = 0; i < g_interiors.size(); ++i) {
    Interior& it = g_interiors[i];
    if (it.model != model) continue;
    if (in_cockpit) {
      it.other = frame;
      it.other_seen = true;
    }
    if (!it.out || (!in_cockpit && frame - it.shown < kSettleFrames)) continue;
    if (Holds(base, it)) {
      Write(base, it, false);
    } else {
      g_interiors.erase(g_interiors.begin() + ptrdiff_t(i--));
    }
  }
}

}  // namespace

uint32_t CockpitFlag(const uint8_t* base, uint32_t camera, uint32_t flag) {
  if (!(flag & 0xFF) || !camera) return flag;
  return Showing(base, camera) ? kDriverFlag : flag;
}

Playback::Playback(uint8_t* base, uint32_t presentation, uint32_t view) {
  t_driver_view = false;
  if (!Enabled() || !view || !Plausible(presentation) || !base[presentation + kPresentationFocus]) return;
  t_driver_view = base[view + kViewInCockpit] == kDriverFlag;
}
Playback::~Playback() { t_driver_view = false; }

void ColumnBeforePlayback(PPCContext& ctx, uint8_t* base) {
  const uint32_t presentation = ctx.r3.u32, view = ctx.r5.u32;
  if (!t_driver_view && g_interiors.empty()) return;
  const uint32_t model = Load32(base, presentation + kPresentationModel);
  if (!Plausible(model)) return;
  const uint32_t frame = aspect::RenderFrame();
  if (!t_driver_view) {
    DrawnOtherwise(base, model, base[view + kViewInCockpit] != 0 && base[presentation + kPresentationFocus], frame);
    return;
  }
  const Row* row = FindMedia(MediaName(base, model));
  if (row && row->buffers) DrawnInDriverView(ctx, base, model, row, frame);
}

}  // namespace fm4::driver_view

namespace dv = fm4::driver_view;

// The camera button of a race and of a replay. A press in the cockpit view with a driver view to show turns it on and stays
// in the cockpit camera.
REX_HOOK_RAW(sub_82689528) {
  const uint32_t manager = ctx.r3.u32, from = uint32_t(ctx.lr);
  const bool replay = from == dv::kReplayButtonReturn && !fm4::benchmark::Active();
  if (dv::Enabled() && (ctx.r4.u32 & 0xFF) == 1 && (from == dv::kButtonReturn || replay) &&
      dv::Load32(base, manager + dv::kManagerType) == dv::kCockpitType && !dv::CameraForced(base)) {
    const dv::Place place = replay ? dv::Place::kReplay : dv::Place::kRace;
    const uint32_t camera = dv::Load32(base, manager + dv::kManagerCamera);
    const dv::Row* row = dv::Find(dv::CarOf(base, camera));
    switch (dv::OnPress(row != nullptr, dv::IsOn(place, camera))) {
      case dv::Press::kDriverView:
        dv::Set(place, camera, manager, true);
        if (!replay) dv::Choose(base, true);
        fm4::camera_cuts::NoteCut(manager);
        REXLOG_INFO("[driver view] on{}: {} (car {}), the eye {:.1f} cm forward, {:.1f} cm up", replay ? " in the replay" : "",
                    row->media, row->car_id, row->forward * 100, row->up * 100);
        if (replay) {  // a paused replay's camera moves only when it is told to, as after a switch
          fm4::guest::Guest g(ctx, base);
          g.CallVirtual(camera, dv::kCameraUpdate, {camera, 0, 0});
        }
        return;
      case dv::Press::kLeaveDriverView:
        dv::Set(place, camera, manager, false);
        if (!replay) dv::Choose(base, false);
        REXLOG_INFO("[driver view] off{}", replay ? " in the replay" : "");
        break;
      case dv::Press::kGame:
        break;
    }
  }
  // The replay goes on to another camera, by the button or the list: its cockpit view comes first the next time round.
  if (from == dv::kReplayButtonReturn || from == dv::kReplayListReturn) {
    dv::Set(dv::Place::kReplay, dv::Load32(base, manager + dv::kManagerCockpit), manager, false);
  }
  __imp__sub_82689528(ctx, base);
}

// The camera manager of a new race or replay: a race has the driver view again when it was the last choice (the game itself
// starts in the saved camera), a replay starts without. In split screen both players start in the game's own.
REX_HOOK_RAW(sub_82690960) {
  const uint32_t manager = ctx.r3.u32;
  __imp__sub_82690960(ctx, base);
  if (!dv::Enabled()) return;
  dv::Start(dv::Load32(base, manager + dv::kManagerCockpit), manager, dv::Chosen() && !dv::SplitScreen(base));
}

// The world's mode: a replay that opens starts without the driver view, whatever the one before it was left in.
REX_HOOK_RAW(sub_826DEF58) {
  if (dv::OpensReplay(int32_t(dv::Load32(base, ctx.r3.u32 + dv::kWorldMode)), ctx.r4.s32)) dv::OpenReplay();
  __imp__sub_826DEF58(ctx, base);
}

// The cockpit camera's update: the eye and the point it looks at moved by the car's row, turned into the world by the
// car's own mount, while the head is within 45 degrees (past them the game takes the eye out of the car).
REX_HOOK_RAW(sub_8268CF90) {
  const uint32_t camera = ctx.r3.u32, from = uint32_t(ctx.lr);
  __imp__sub_8268CF90(ctx, base);
  const dv::Row* row = dv::Showing(base, camera);
  if (!row || std::fabs(dv::LoadF(base, camera + dv::kCameraYaw)) > dv::kYawInside) return;
  const uint32_t mount = dv::Load32(base, camera + dv::kCameraMount);
  if (!dv::Plausible(mount)) return;
  fm4::guest::Guest g(ctx, base);
  const uint32_t scratch = (g.Alloc(0x70) + 0xF) & ~0xFu;
  // Three places in the car: its origin, the eye's move, a meter up.
  const float in_car[3][3] = {{0, 0, 0}, {0, row->up, row->forward}, {0, 1, 0}};
  float at[3][3];
  for (int k = 0; k < 3; ++k) {
    for (uint32_t i = 0; i < 4; ++i) dv::StoreF(base, scratch + 4 * i, i < 3 ? in_car[k][i] : 0.0f);
    const uint32_t out = g.CallVirtual(mount, dv::kMountToWorld, {scratch + 0x20, mount, scratch});
    if (!dv::Plausible(out)) return;
    for (uint32_t i = 0; i < 3; ++i) at[k][i] = dv::LoadF(base, out + 4 * i);
  }
  float eye[3], look[3], length = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    const float d = at[1][i] - at[0][i];
    if (!(std::fabs(d) < 1.0f)) return;
    eye[i] = dv::LoadF(base, camera + dv::kCameraEye + 4 * i);
    look[i] = dv::LoadF(base, camera + dv::kCameraLookAt + 4 * i);
    length += (look[i] - eye[i]) * (look[i] - eye[i]);
    eye[i] += d;
    look[i] += d;
  }
  const float tilt = dv::Tilt(*row, dv::HalfHeight(ctx, base, camera, from == dv::kSwitchUpdate || from == dv::kCarUpdate));
  const float rise = std::sqrt(length) * std::tan(tilt);
  for (uint32_t i = 0; i < 3; ++i) {
    dv::StoreF(base, camera + dv::kCameraEye + 4 * i, eye[i]);
    dv::StoreF(base, camera + dv::kCameraLookAt + 4 * i, look[i] + rise * (at[2][i] - at[0][i]));
  }
  // Logged when it changes by half a degree.
  static std::atomic<int> logged{0};
  const int half_degrees = int(std::lround(tilt * 114.59156f));
  if (logged.exchange(half_degrees, std::memory_order_relaxed) != half_degrees) {
    REXLOG_INFO("[driver view] {}: the view tilted by {:.1f} degrees", row->media, tilt * 57.29578f);
  }
}

// A command list of the car being played back: the steering wheel's two are left out of a driver view.
REX_HOOK_RAW(sub_8230FF80) {
  if (dv::t_driver_view && (ctx.r6.u32 == dv::kWheelLists[0] || ctx.r6.u32 == dv::kWheelLists[1])) return;
  __imp__sub_8230FF80(ctx, base);
}

// The driver's hands and arms (car model, view), drawn for the car the camera is in: not in a driver view.
REX_HOOK_RAW(sub_828FF098) {
  const uint32_t view = ctx.r4.u32;
  if (dv::Enabled() && view && base[view + dv::kViewInCockpit] == dv::kDriverFlag) return;
  __imp__sub_828FF098(ctx, base);
}
