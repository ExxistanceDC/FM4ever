// Photo mode's START cycle (GitHub issue 134).
//
// Both photo modes - in a race or replay (ForzaUI::CPhotoModeIngame) and the garage's CARS > TAKE PHOTO
// (ForzaUI::CPhotoModeShowroom) - share CPhotoModeBase's input, sub_825B98A0. Its START (menus' context 8,
// action 0x4D) is the game's own HUD toggle: in the camera state (+1624 = 0) it sets the state to 2 and plays
// the scene event FULL_SCREEN_MODE (sub_822B1C88), which takes the overlay away but for the focus reticle
// (scene 516_i_effectsmode's FOCUS_RETICLE, the texture UI4\HUD\Photomode_Focus_Reticle); START or B in state
// 2 calls sub_825B7ED8(1): RETURN_FROM_FULLSCREEN and state 0. A in state 2 takes the photo (state 3,
// PRE_SAVE_MODE) or opens the Big Shot's box. Nothing else reads the state.
//
// Two additions, the game otherwise left as it is:
//   - START cycles three views: the camera's START is FM4's own (its full-screen view,
//     the reticle still shown); the next START is kept from the game - the state held at 3 over that hand-over,
//     where START does nothing and ends the input - and the clean view starts: the executor leaves out the
//     reticle's draws too (renderer\exec\hud.h g_photo_full_screen, Executor::PhotoReticle); the third START is
//     FM4's own again (RETURN_FROM_FULLSCREEN). The clean view ends the moment FM4's view does (the state read
//     before and after the game handles the input: START, B, a photo), while A is held (back once A is let go
//     with no photo), and with the cycle when another screen takes the input or the photo screen stops getting
//     it, so the frames of a photo or a Big Shot are drawn as without this. Ended by FM4's own return to its
//     overlay, the reticle stays out of the frames drawn until they reach that return (Skip's `returning`).
//   - The prompt: START with the game's own HelpButtons IDS_HideUI ("HIDE UI", in every language) in the
//     photo screen's help bar (+1628) while START does something there (states 0 and 2), last in the row. The
//     game builds the bar with A, B, X, Y and RB (sub_825B78A0) and puts X, Y and RB back after a photo
//     (sub_825B7ED8, at the end), so START is moved back to the end when something lands after it. The bar is
//     part of the overlay: FULL_SCREEN_MODE takes it away with the rest.
#include "game/photo_hud.h"

#include <atomic>
#include <chrono>

#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "exec/hud.h"
#include "game/guest_call.h"

REX_EXTERN(__imp__sub_822B1A18);  // a localized string (out TRef*, table name, string id)
REX_EXTERN(sub_8263F978);         // help bar: add an item (bar, kind, TRef* label)
REX_EXTERN(sub_82675388);         // CDynamicListDataSource: erase item (source, index)
REX_EXTERN(sub_822D0AC8);         // an input action read (input, context, action, consume)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

// The photo screens (their vtables as their constructors store them; RTTI .?AVCPhotoModeIngame@ForzaUI@@ and
// .?AVCPhotoModeShowroom@ForzaUI@@, slot 9 their input).
constexpr uint32_t kIngameVtable = 0x820427DC;
constexpr uint32_t kShowroomVtable = 0x82042904;
// CPhotoModeBase: its state (0 the camera, 1 EFFECTS MODE, 2 the full-screen view, 3 after TAKE PHOTO) and
// its help bar.
constexpr uint32_t kState = 1624, kBar = 1628;
constexpr uint32_t kStateCamera = 0, kStateFullScreen = 2, kStateHold = 3;
// The START that opened FM4's full-screen view is not the second one (the same press, seen again).
constexpr auto kSamePress = std::chrono::milliseconds(100);
// No input to the photo screen for this long: photo mode was left.
constexpr auto kLost = std::chrono::milliseconds(250);

// The help bar (ForzaUI::CHelpButtonBar): its items in a CDynamicListDataSource at +316, 0x38 bytes each,
// the button kind at +8 (the picture table 0x82D6EEA8: 0 A, 1 B, 2 X, 3 Y, 4 START, ... 8 RB); its list
// part at +0x6C redraws through its vtable +0x28.
constexpr uint32_t kBarSource = 316, kBarList = 0x6C, kListRefresh = 0x28;
constexpr uint32_t kSourceBegin = 0x18, kSourceEnd = 0x1C;
constexpr uint32_t kItemSize = 0x38, kItemKind = 8;
constexpr uint32_t kButtonStart = 4;
// The label: HelpButtons IDS_HideUI, its id in the global its static initialiser (sub_82D1EDC8) fills.
constexpr uint32_t kHelpButtonsTable = 0x8200A344;  // "HelpButtons"
constexpr uint32_t kIdsHideUi = 0x82DE00A0;

// The clean view: the player's second START in FM4's full-screen view (the reticle left out).
std::atomic<bool> g_clean{false};
// The executor's skip as set now (the clean view, A not held).
std::atomic<bool> g_skip{false};

// Game thread only (the UI's input hand-over).
struct Photo {
  uint32_t root = 0, screen = 0;  // the photo screen with the input, and the screen its input came down from
  Clock::time_point at{};         // when it last had it
  Clock::time_point full_at{};    // when FM4's full-screen view started (its START seen through)
  uint32_t swallowed = 0;         // the screen whose state is held at 3 over this hand-over (a START kept from it)
  uint32_t last_state = 0;        // its state before this hand-over
} g_photo;
bool g_label_logged = false;

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

bool PhotoScreen(const uint8_t* base, uint32_t screen) {
  if (!Plausible(screen)) return false;
  const uint32_t vtable = Load32(base, screen);
  return vtable == kIngameVtable || vtable == kShowroomVtable;
}

// `returning`: the skip ends with the game's own return to its overlay (RETURN_FROM_FULLSCREEN). The frames
// still on their way to the screen draw the reticle at full opacity until the scene's DEFAULT slide reaches
// them, which takes the reticle away and fades it in after the overlay; the executor keeps those frames'
// reticle out (renderer\exec\hud.h g_photo_return), so it comes back with the HUD, not on its own first.
void Skip(bool on, bool returning = false) {
  if (g_skip.exchange(on, std::memory_order_relaxed) == on) return;
  if (!on && returning) renderer::exec::g_photo_return.store(true, std::memory_order_relaxed);
  renderer::exec::g_photo_full_screen.store(on, std::memory_order_relaxed);
}

void Clean(bool on, const char* why, bool returning = false) {
  if (g_clean.exchange(on, std::memory_order_relaxed) == on) return;
  REXLOG_INFO("[photo hud] the clean view {} ({})", on ? "on: the reticle left out too" : "off", why);
  if (!on) Skip(false, returning);
}

// The photo screen with the input, `state` its state now: the clean view lasts while FM4's full-screen view
// does; the skip also waits while A is held (a photo or the Big Shot's box).
void Update(uint32_t state) {
  if (state != kStateFullScreen) {
    Clean(false, "FM4's view ended", true);
    return;
  }
  if (!g_clean.load(std::memory_order_relaxed)) return;
  fm4::host_input::PadState pad;
  fm4::host_input::ReadPads(&pad);
  Skip(!(pad.buttons & rex::input::X_INPUT_GAMEPAD_A));
}

// The game's own START this hand-over: the action the photo screen reads (menus' context 8, 0x4D), not consumed.
bool StartFires(PPCContext& ctx, uint8_t* base, uint32_t input) {
  Guest g(ctx, base);
  return (g.Call(sub_822D0AC8, {input, 8, 0x4D, 0}) & 0xFF) != 0;
}

// The START item's index in the bar and the item count; -1 when it has none.
int StartItem(const uint8_t* base, uint32_t source, int* count) {
  *count = 0;
  const uint32_t begin = Load32(base, source + kSourceBegin), end = Load32(base, source + kSourceEnd);
  if (!Plausible(begin) || end < begin || end - begin > 16 * kItemSize) return -1;
  int found = -1;
  for (uint32_t i = 0; begin + (i + 1) * kItemSize <= end; ++i) {
    if (Load32(base, begin + i * kItemSize + kItemKind) == kButtonStart) found = int(i);
    ++*count;
  }
  return found;
}

void Label(PPCContext& ctx, uint8_t* base, uint32_t bar, bool want) {
  if (!Plausible(bar)) return;
  const uint32_t source = Load32(base, bar + kBarSource);
  if (!Plausible(source)) return;
  int count = 0;
  const int index = StartItem(base, source, &count);
  const bool last = index >= 0 && index == count - 1;
  if (want ? last : index < 0) return;
  Guest g(ctx, base);
  if (index >= 0) g.Call(sub_82675388, {source, uint32_t(index)});
  if (want) {
    const uint32_t slot = g.Alloc(4);
    Store32(base, slot, 0);
    g.Call(__imp__sub_822B1A18, {slot, kHelpButtonsTable, Load32(base, kIdsHideUi)});
    const uint32_t text = Load32(base, slot);
    if (text) {
      g.Call(sub_8263F978, {bar, kButtonStart, slot});  // the item takes its own reference
      g.CallVirtual(text, 8, {text});                   // and this one is let go
    }
    if (!g_label_logged) {
      g_label_logged = true;
      REXLOG_INFO("[photo hud] START HIDE UI {} the photo help bar {:08X}", text ? "added to" : "not found for", bar);
    }
  }
  g.Reset();
  g.CallVirtual(bar + kBarList, kListRefresh, {bar + kBarList});
}

}  // namespace

namespace fm4::photo_hud {

void BeforeInput(PPCContext& ctx, uint8_t* base, uint32_t root, uint32_t screen, uint32_t input) {
  const Clock::time_point now = Clock::now();
  if (!PhotoScreen(base, screen)) {
    if (!g_clean.load(std::memory_order_relaxed)) return;
    if (screen && root == g_photo.root) {
      Clean(false, "another screen took the input");
    } else if (now - g_photo.at > kLost) {
      Clean(false, "photo mode left");
    }
    return;
  }
  if (screen != g_photo.screen || now - g_photo.at > kLost) Clean(false, "a new photo mode visit");
  g_photo.root = root;
  g_photo.screen = screen;
  g_photo.at = now;
  const uint32_t state = Load32(base, screen + kState);
  g_photo.last_state = state;
  Update(state);
  // The bar here, where the screen is certainly alive (the walk just found it taking the input): a state
  // the game changed in the last hand-over shows in the bar one hand-over later.
  Label(ctx, base, Load32(base, screen + kBar), state == kStateCamera || state == kStateFullScreen);
  // The second START: kept from the game (its state held at 3 over this hand-over, where START does nothing
  // and ends the input), and the clean view starts. Not the START that opened FM4's view (kSamePress).
  if (state == kStateFullScreen && !g_clean.load(std::memory_order_relaxed) && Plausible(input) &&
      now - g_photo.full_at > kSamePress && StartFires(ctx, base, input)) {
    Store32(base, screen + kState, kStateHold);
    g_photo.swallowed = screen;
    Clean(true, "START");
    Update(kStateFullScreen);
  }
}

void AfterInput(uint8_t* base, uint32_t screen) {
  if (g_photo.swallowed) {
    const uint32_t held = g_photo.swallowed;
    g_photo.swallowed = 0;
    if (PhotoScreen(base, held) && Load32(base, held + kState) == kStateHold) {
      Store32(base, held + kState, kStateFullScreen);
    } else {
      Clean(false, "the screen changed over the kept START");
    }
    return;
  }
  if (!PhotoScreen(base, screen)) return;
  const uint32_t state = Load32(base, screen + kState);
  if (state == kStateFullScreen && g_photo.last_state != kStateFullScreen) g_photo.full_at = Clock::now();
  // The game left its full-screen view in this hand-over (START, B, a photo): the reticle back with its HUD.
  if (state != kStateFullScreen) Clean(false, "FM4's view ended", true);
}

}  // namespace fm4::photo_hud