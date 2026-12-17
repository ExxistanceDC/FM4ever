// Unit test of the KEY BINDINGS screen's logic (app\keybind_model.h): the tabs' rows, the caps'
// words, "press a key" (keys held at the start, Esc to cancel or held to bind, Alt, reserved keys, mouse buttons),
// a clash and REPLACE, UNBOUND, the lock-out of MENUS' SELECT / BACK / D-pad, RESET (an action, a tab, every tab),
// the leave warning, and the save round trip (the overrides written, read back, give the keys edited) over random
// edits in both layouts. Built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_keybind_model_test
//   out\fm4\fm4_keybind_model_test.exe        (exit code 0 = every case passed)
#include <array>
#include <cstdio>
#include <initializer_list>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "app/keybind_model.h"

using namespace fm4::keyboard_pad;

namespace {

int g_failed = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

size_t At(Group group, const char* id) { return size_t(FindAction(group, id)); }

KeyList K(std::initializer_list<uint8_t> keys) {
  KeyList list;
  for (uint8_t k : keys) list.Add(k);
  return list;
}

constexpr uint8_t W = 'W', S = 'S', A = 'A', D = 'D', G = 'G', F = 'F';
constexpr uint8_t kEnter = 0x0D, kEsc = 0x1B, kSpace = 0x20, kUp = 0x26, kDown = 0x28, kBackspace = 0x08;
constexpr uint8_t kRmb = 0x02, kLmb = 0x01, kAlt = 0x12, kF5 = 0x74, kNum0 = 0x60, kNum2 = 0x62;

BindingSet FromTexts(const char* menu, const char* race, const char* camera, std::vector<std::string>* problems) {
  Overrides o;
  for (const auto& [g, text] : {std::pair{Group::kMenus, menu}, std::pair{Group::kRace, race},
                                std::pair{Group::kCameras, camera}}) {
    const auto p = ParseOverrides(g, text, &o);
    if (problems) problems->insert(problems->end(), p.begin(), p.end());
  }
  return BindingSet(std::move(o), problems);
}

// The editor's keys saved and read back: the same keys, no problem line.
bool RoundTrip(const BindingsEditor& e) {
  const Overrides o = e.ToOverrides();
  std::vector<std::string> problems;
  const std::string m = FormatOverrides(Group::kMenus, o), r = FormatOverrides(Group::kRace, o),
                    c = FormatOverrides(Group::kCameras, o);
  const BindingSet set = FromTexts(m.c_str(), r.c_str(), c.c_str(), &problems);
  if (!problems.empty()) {
    for (const auto& p : problems) std::printf("  problem: %s\n", p.c_str());
    return false;
  }
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    for (size_t i = 0; i < Actions(g).size(); ++i) {
      if (!(set.Keys(g, e.layout(), i) == e.Keys(g, i))) {
        std::printf("  differs: %s.%s (menu \"%s\" race \"%s\" camera \"%s\")\n", CvarName(g), Actions(g)[i].id,
                    m.c_str(), r.c_str(), c.c_str());
        return false;
      }
    }
  }
  return ChangedCount(set, e.layout()) == e.ChangedCount();
}

bool NeedsKeyKept(const BindingsEditor& e) {
  for (size_t i = 0; i < Actions(Group::kMenus).size(); ++i) {
    if (Actions(Group::kMenus)[i].guard == Guard::kNeedsKey && e.Keys(Group::kMenus, i).count == 0) return false;
  }
  return true;
}

void TestLabelsAndRows() {
  Check(CapLabel(W) == "W" && CapLabel('5') == "5" && CapLabel(kNum0) == "NUM 0", "caps: letters, digits, numpad");
  Check(CapLabel(0x05) == "MOUSE BACK" && CapLabel(0x06) == "MOUSE FORWARD" && CapLabel(0x0A) == "WHEEL UP" &&
            CapLabel(0x0B) == "WHEEL DOWN",
        "caps: the side buttons and the wheel in whole words");
  Check(CapLabel(kEnter) == "ENTER" && CapLabel(kEsc) == "ESC" && CapLabel(0x21) == "PG UP" &&
            CapLabel(0x22) == "PG DN" && CapLabel(kRmb) == "RMB" && CapLabel(0xDB) == "[" && CapLabel(0x6D) == "NUM -",
        "caps: the menus' key names");
  for (int k = 1; k < 256; ++k) {
    if (!KeyName(uint8_t(k)).empty() && CapLabel(uint8_t(k)).empty()) Check(false, "caps: a named key without words");
  }
  const auto menus = TabRows(Group::kMenus);
  std::set<size_t> seen;
  for (const TabRow& r : menus) {
    if (r.kind == TabRow::Kind::kAction) seen.insert(r.action);
  }
  Check(menus.size() == Actions(Group::kMenus).size() && seen.size() == menus.size(), "MENUS: every action once");
  Check(menus[0].action == At(Group::kMenus, "a") && menus[1].action == At(Group::kMenus, "b") &&
            menus.back().action == At(Group::kMenus, "list_down"),
        "MENUS: SELECT, BACK first, LIST DOWN last");
  Check(std::string(Actions(Group::kMenus)[menus[0].action].label) == "SELECT", "MENUS: A is SELECT");
  Check(TabRows(Group::kRace).size() == 20 && std::string(Actions(Group::kRace)[0].label) == "GAS" &&
            std::string(Actions(Group::kRace)[19].label) == "MOUSE CAMERA (HOLD)",
        "RACE: 20 rows, GAS first, MOUSE CAMERA (HOLD) last");
  {
    // GitHub issue 81: the mouse camera on the right button is the template, rebound it counts.
    Check(ChangedCount(BindingSet::Defaults(), Layout::kNumpad) == 0, "mouse camera: the templates unchanged");
    Overrides o;
    ParseOverrides(Group::kRace, "mouse_camera=X1", &o);
    Check(ChangedCount(BindingSet(o), Layout::kNumpad) == 1, "mouse_camera=X1: one change");
  }
  const auto cams = TabRows(Group::kCameras);
  size_t inherited = 0;
  for (const TabRow& r : cams) inherited += r.kind == TabRow::Kind::kInherited ? 1 : 0;
  Check(cams.size() == 6 + 1 + 8 && cams[6].kind == TabRow::Kind::kHeading && inherited == 8,
        "CAMERAS: six actions, a heading, eight greyed MENUS rows");
  Check(kActionCount == Actions(Group::kMenus).size() + Actions(Group::kRace).size() + Actions(Group::kCameras).size(),
        "kActionCount");
}

void TestCapture() {
  std::array<bool, 256> keys{};
  KeyCapture c;
  // Started by Enter (held), Enter does not count until let go; then W is the key.
  keys[kEnter] = true;
  c.Begin();
  Check(c.Update(keys.data(), 0.0).kind == KeyCapture::Kind::kWaiting, "capture: arming");
  Check(c.Update(keys.data(), 0.1).kind == KeyCapture::Kind::kWaiting, "capture: the starting Enter held");
  keys[kEnter] = false;
  c.Update(keys.data(), 0.2);
  keys[W] = true;
  auto e = c.Update(keys.data(), 0.3);
  Check(e.kind == KeyCapture::Kind::kKey && e.key == W && !c.active(), "capture: W");
  // Enter pressed again after its release counts.
  keys = {};
  keys[kEnter] = true;
  c.Begin();
  c.Update(keys.data(), 0.0);
  keys[kEnter] = false;
  c.Update(keys.data(), 0.1);
  keys[kEnter] = true;
  e = c.Update(keys.data(), 0.2);
  Check(e.kind == KeyCapture::Kind::kKey && e.key == kEnter, "capture: Enter pressed anew");
  // Esc tapped cancels; held a second it is the key.
  keys = {};
  c.Begin();
  c.Update(keys.data(), 0.0);
  keys[kEsc] = true;
  Check(c.Update(keys.data(), 1.0).kind == KeyCapture::Kind::kWaiting && c.EscHeld(1.0) == 0.0f,
        "capture: Esc down");
  Check(c.EscHeld(1.5) > 0.49f && c.EscHeld(1.5) < 0.51f, "capture: Esc half held");
  keys[kEsc] = false;
  Check(c.Update(keys.data(), 1.4).kind == KeyCapture::Kind::kCancel && !c.active(), "capture: Esc tapped cancels");
  c.Begin();
  c.Update(keys.data(), 2.0);
  keys[kEsc] = true;
  c.Update(keys.data(), 2.1);
  Check(c.Update(keys.data(), 2.9).kind == KeyCapture::Kind::kWaiting, "capture: Esc held under a second");
  keys[W] = true;
  Check(c.Update(keys.data(), 3.0).kind == KeyCapture::Kind::kWaiting, "capture: other keys wait while Esc is held");
  e = c.Update(keys.data(), 3.15);
  Check(e.kind == KeyCapture::Kind::kKey && e.key == kEsc, "capture: Esc held a second is Esc");
  // Reserved keys refused, the capture goes on; Alt and what is pressed with it pass.
  keys = {};
  c.Begin();
  c.Update(keys.data(), 0.0);
  keys[kF5] = true;
  e = c.Update(keys.data(), 0.1);
  Check(e.kind == KeyCapture::Kind::kRefused && e.key == kF5 && c.active(), "capture: F5 refused");
  Check(c.Update(keys.data(), 0.2).kind == KeyCapture::Kind::kWaiting, "capture: F5 refused once");
  keys[kF5] = false;
  keys[kAlt] = true;
  e = c.Update(keys.data(), 0.3);
  Check(e.kind == KeyCapture::Kind::kRefused && e.key == kAlt, "capture: Alt refused");
  keys[kEnter] = true;
  Check(c.Update(keys.data(), 0.4).kind == KeyCapture::Kind::kWaiting, "capture: Alt+Enter is the window's");
  keys[kAlt] = false;
  Check(c.Update(keys.data(), 0.5).kind == KeyCapture::Kind::kWaiting, "capture: Enter held from Alt+Enter");
  keys[kEnter] = false;
  c.Update(keys.data(), 0.6);
  // A key with no name passes; a mouse button is a key; the click that started it is not.
  keys = {};
  keys[kLmb] = true;
  c.Begin();
  c.Update(keys.data(), 0.0);
  keys[0xE2] = true;  // ISO's extra key: no name
  Check(c.Update(keys.data(), 0.1).kind == KeyCapture::Kind::kWaiting && c.active(), "capture: no-name key passed");
  keys[kLmb] = false;
  c.Update(keys.data(), 0.2);
  keys[kLmb] = true;
  e = c.Update(keys.data(), 0.3);
  Check(e.kind == KeyCapture::Kind::kKey && e.key == kLmb, "capture: the left button, clicked anew");
  // The side buttons and a wheel notch (a momentary press of its key) are keys too.
  for (uint8_t k : {uint8_t(0x05), uint8_t(0x06), uint8_t(0x0A), uint8_t(0x0B)}) {
    keys = {};
    c.Begin();
    c.Update(keys.data(), 0.0);
    keys[k] = true;
    e = c.Update(keys.data(), 0.05);
    Check(e.kind == KeyCapture::Kind::kKey && e.key == k && !c.active(), "capture: a side button or a wheel notch");
  }
  // A notch held as the capture starts (the wheel bound to A started it) counts only after it is let go.
  keys = {};
  keys[0x0B] = true;
  c.Begin();
  c.Update(keys.data(), 0.0);
  Check(c.Update(keys.data(), 0.02).kind == KeyCapture::Kind::kWaiting, "capture: the starting notch held");
  keys[0x0B] = false;
  c.Update(keys.data(), 0.05);
  keys[0x0B] = true;
  e = c.Update(keys.data(), 0.1);
  Check(e.kind == KeyCapture::Kind::kKey && e.key == 0x0B, "capture: the next notch");
  // Stopped: nothing.
  c.Stop();
  keys[G] = true;
  Check(c.Update(keys.data(), 0.4).kind == KeyCapture::Kind::kWaiting, "capture: stopped");
}

void TestEditor() {
  for (Layout layout : {Layout::kNumpad, Layout::kNoNumpad}) {
    BindingsEditor e(BindingSet::Defaults(), layout);
    Check(!e.Dirty() && e.ChangedCount() == 0 && !e.FirstEssentialUnbound(), "editor: the defaults");
    Check(e.Shared(Group::kRace, At(Group::kRace, "look_back")) &&
              e.Shared(Group::kRace, At(Group::kRace, "look_straight_back")) &&
              !e.Shared(Group::kRace, At(Group::kRace, "accelerate")),
          "editor: the template's shared keys");
    Check(RoundTrip(e) && e.ToOverrides().Count() == 0, "editor: the defaults save as nothing");
  }
  const size_t gas = At(Group::kRace, "accelerate"), handbrake = At(Group::kRace, "handbrake");
  // A clash: W for HANDBRAKE.
  BindingsEditor e(BindingSet::Defaults(), Layout::kNumpad);
  auto check = e.Try(Group::kRace, handbrake, 0, W);
  Check(check.verdict == BindingsEditor::Verdict::kClash && check.holders == std::vector<size_t>{gas},
        "clash: W is GAS");
  e.Take(Group::kRace, handbrake, 0, W);
  Check(e.Keys(Group::kRace, handbrake) == K({W}) && e.Keys(Group::kRace, gas).count == 0, "REPLACE: GAS unbound");
  Check(e.Changed(Group::kRace, gas) && e.Changed(Group::kRace, handbrake) && e.Dirty() && e.ChangedCount() == 2,
        "REPLACE: two rows changed");
  Check(e.FirstEssentialUnbound() == gas, "leave warning: GAS has no key");
  Check(FormatOverrides(Group::kRace, e.ToOverrides()) == "accelerate=;handbrake=W", "REPLACE saved");
  Check(RoundTrip(e), "REPLACE: round trip");
  // A free key goes straight in; the same key again does nothing; a second and third key, never a fourth slot.
  check = e.Try(Group::kRace, gas, 0, kUp);
  Check(check.verdict == BindingsEditor::Verdict::kClash, "Up is TELEMETRY UP's (numpad layout)");
  check = e.Try(Group::kRace, gas, 0, G);
  Check(check.verdict == BindingsEditor::Verdict::kTake && check.holders.empty(), "G is free");
  e.Take(Group::kRace, gas, 0, G);
  Check(e.Try(Group::kRace, gas, 1, G).verdict == BindingsEditor::Verdict::kSame, "G again: nothing");
  Check(!e.FirstEssentialUnbound(), "GAS has a key again");
  e.Take(Group::kRace, gas, 1, 'J');
  e.Take(Group::kRace, gas, 2, 'K');
  Check(e.Keys(Group::kRace, gas) == K({G, 'J', 'K'}), "three keys");
  e.Take(Group::kRace, gas, 1, 'L');
  Check(e.Keys(Group::kRace, gas) == K({G, 'L', 'K'}), "a slot's key replaced in place");
  Check(RoundTrip(e), "three keys: round trip");
  // Reserved and nameless keys.
  Check(e.Try(Group::kRace, gas, 0, kF5).verdict == BindingsEditor::Verdict::kReserved, "F5 reserved");
  Check(e.Try(Group::kRace, gas, 0, 0xE2).verdict == BindingsEditor::Verdict::kNotAKey, "no-name key");
  // Clear: a slot goes, the keys after it move up; an empty slot.
  Check(e.Clear(Group::kRace, gas, 1) == BindingsEditor::ClearResult::kCleared &&
            e.Keys(Group::kRace, gas) == K({G, 'K'}),
        "CLEAR");
  Check(e.Clear(Group::kRace, gas, 2) == BindingsEditor::ClearResult::kEmpty, "CLEAR an empty slot");
  e.Clear(Group::kRace, gas, 0);
  e.Clear(Group::kRace, gas, 0);
  Check(e.Keys(Group::kRace, gas).count == 0 && e.FirstEssentialUnbound() == gas, "GAS cleared: unbound");
  // RESET an action: its template keys back, taken from the others.
  e.Reset(Group::kRace, gas);
  Check(e.Keys(Group::kRace, gas) == K({W}) && e.Keys(Group::kRace, handbrake).count == 0, "RESET GAS takes W back");
  e.Reset(Group::kRace, handbrake);
  Check(!e.Dirty() && e.ChangedCount() == 0 && RoundTrip(e), "both reset: as at the start");
  // A shared template key: Num 2 for LOOK FORWARD asks for both holders, REPLACE takes it from both.
  const size_t forward = At(Group::kRace, "look_forward");
  check = e.Try(Group::kRace, forward, 1, kNum2);
  Check(check.verdict == BindingsEditor::Verdict::kClash &&
            check.holders == std::vector<size_t>{At(Group::kRace, "look_back"), At(Group::kRace, "look_straight_back")},
        "Num 2: two holders");
  e.Take(Group::kRace, forward, 1, kNum2);
  Check(e.Keys(Group::kRace, At(Group::kRace, "look_back")).count == 0 &&
            e.Keys(Group::kRace, At(Group::kRace, "look_straight_back")).count == 0 && RoundTrip(e),
        "Num 2 taken from both");
  e.Reset(Group::kRace, At(Group::kRace, "look_back"));
  Check(e.Keys(Group::kRace, At(Group::kRace, "look_back")) == K({kNum2}) &&
            e.Keys(Group::kRace, forward) == K({kEnter}) &&
            e.Keys(Group::kRace, At(Group::kRace, "look_straight_back")).count == 0 && RoundTrip(e),
        "RESET LOOK BACK: Num 2 back to it alone");
  e.Reset(Group::kRace);
  Check(!e.Dirty() && RoundTrip(e), "RESET the RACE tab");
}

void TestLockOut() {
  BindingsEditor e(BindingSet::Defaults(), Layout::kNumpad);
  const size_t a = At(Group::kMenus, "a"), b = At(Group::kMenus, "b"), up = At(Group::kMenus, "dpad_up");
  const size_t ls_up = At(Group::kMenus, "ls_up");
  // BACK down to Esc alone: its last key cannot be cleared, nor taken.
  Check(e.Clear(Group::kMenus, b, 2) == BindingsEditor::ClearResult::kCleared &&
            e.Clear(Group::kMenus, b, 1) == BindingsEditor::ClearResult::kCleared,
        "BACK: two keys cleared");
  Check(!e.CanClear(Group::kMenus, b, 0) && e.Clear(Group::kMenus, b, 0) == BindingsEditor::ClearResult::kNeedsKey &&
            e.Keys(Group::kMenus, b) == K({kEsc}),
        "BACK keeps its last key");
  auto check = e.Try(Group::kMenus, a, 2, kEsc);
  Check(check.verdict == BindingsEditor::Verdict::kLastKey && check.holders.front() == b, "Esc is BACK's last key");
  // With a second key BACK can give Esc away.
  e.Take(Group::kMenus, b, 1, kBackspace);
  check = e.Try(Group::kMenus, a, 2, kEsc);
  Check(check.verdict == BindingsEditor::Verdict::kClash, "BACK with two keys: a clash, not a lock-out");
  e.Take(Group::kMenus, a, 2, kEsc);
  Check(e.Keys(Group::kMenus, b) == K({kBackspace}) && NeedsKeyKept(e) && RoundTrip(e), "Esc to SELECT");
  // D-pad up's only key.
  Check(e.Clear(Group::kMenus, up, 0) == BindingsEditor::ClearResult::kNeedsKey, "D-PAD UP keeps Up");
  // A reset that would leave D-pad up keyless gives it its template back: W on D-pad up alone, then LEFT STICK UP
  // reset takes W back.
  e.Take(Group::kMenus, up, 0, W);
  Check(e.Keys(Group::kMenus, up) == K({W}) && e.Keys(Group::kMenus, ls_up).count == 0, "W to D-PAD UP");
  e.Reset(Group::kMenus, ls_up);
  Check(e.Keys(Group::kMenus, ls_up) == K({W}) && e.Keys(Group::kMenus, up) == K({kUp}) && NeedsKeyKept(e) &&
            RoundTrip(e),
        "RESET LEFT STICK UP: D-PAD UP gets Up back");
  e.ResetAll();
  Check(!e.Dirty() && e.ToOverrides().Count() == 0, "RESET every tab");
}

void TestCamerasAndKept() {
  // CAMERAS taking a MENUS key: no clash (the tabs are apart), the greyed row loses it, MENUS keeps it.
  BindingsEditor e(BindingSet::Defaults(), Layout::kNumpad);
  const size_t zoom_in = At(Group::kCameras, "zoom_in"), ls_up = At(Group::kMenus, "ls_up");
  Check(e.Inherited(ls_up) == K({W}), "MOVE FORWARD inherits W");
  Check(e.Try(Group::kCameras, zoom_in, 0, W).verdict == BindingsEditor::Verdict::kTake, "W free in CAMERAS");
  e.Take(Group::kCameras, zoom_in, 0, W);
  Check(e.Inherited(ls_up).count == 0 && e.Keys(Group::kMenus, ls_up) == K({W}) && RoundTrip(e),
        "CAMERAS has W; MENUS keeps it");
  // An override of the start that equals the template here is kept when the action is not touched, so it still
  // holds in the other layout.
  std::vector<std::string> problems;
  const BindingSet saved = FromTexts("", "handbrake=Numpad0", "", &problems);
  BindingsEditor kept(saved, Layout::kNumpad);
  Check(kept.ChangedCount() == 0, "Num 0 is the numpad template's handbrake");
  kept.Take(Group::kRace, At(Group::kRace, "accelerate"), 1, kUp);
  const Overrides o = kept.ToOverrides();
  Check(o.at(Group::kRace, At(Group::kRace, "handbrake")) == K({kNum0}), "an untouched override kept");
  Check(RoundTrip(kept), "kept override: round trip");
  // Changed and put back as it was at the start: as if untouched, the override stays.
  kept.Take(Group::kRace, At(Group::kRace, "handbrake"), 0, G);
  kept.Take(Group::kRace, At(Group::kRace, "handbrake"), 0, kNum0);
  Check(kept.ToOverrides().at(Group::kRace, At(Group::kRace, "handbrake")) == K({kNum0}), "back as at the start: kept");
  // From the defaults, an action changed and put back on its template has no override.
  BindingsEditor back(BindingSet::Defaults(), Layout::kNumpad);
  back.Take(Group::kRace, At(Group::kRace, "handbrake"), 0, G);
  back.Take(Group::kRace, At(Group::kRace, "handbrake"), 0, kNum0);
  Check(back.ToOverrides().Count() == 0 && !back.Dirty(), "back on the template: no override");
  // ChangedCount from a set (the KEY BINDINGS row's value).
  const BindingSet two = FromTexts("x=G", "accelerate=W,Up", "", &problems);
  Check(ChangedCount(two, Layout::kNumpad) == 3, "row value: X, GAS and TELEMETRY UP (Up taken)");
  Check(problems.empty(), "no problem lines");
}

void TestRandomRoundTrips() {
  // Random edits as a player makes them (the screen only Takes after Try said kTake or kClash), in both layouts,
  // from the defaults and from a saved set: every step keeps MENUS' guarded actions keyed and saves to exactly the
  // keys shown.
  const uint8_t pool[] = {W, S, A, D, G, F, 'Q', 'E', 'R', 'T', kEnter, kEsc, kSpace, kUp, kDown, 0x25, 0x27,
                          kBackspace, kNum0, kNum2, 0x64, 0x66, 0x69, 0x67, 0x68, 0x09, 0x10, 0x11, kRmb, kLmb, 0x04,
                          0x21, 0x22, 0xDB, 0xDD, 0xBD, 0xBB, 'I', 'J', 'K', 'L', 'Z', 'X', 'C', 'V', 'H', kF5,
                          0x05, 0x06, 0x0A, 0x0B};  // the side buttons and the wheel (stage 6)
  std::mt19937 rng(426);
  int steps = 0, bad = 0;
  for (int run = 0; run < 400; ++run) {
    const Layout layout = run % 2 ? Layout::kNoNumpad : Layout::kNumpad;
    std::vector<std::string> problems;
    const BindingSet start = run % 3 == 0 ? FromTexts("a=Space,Return;x=G", "accelerate=W,Up;pause=", "zoom_in=Z,PageUp",
                                                      &problems)
                                          : BindingSet::Defaults();
    BindingsEditor e(start, layout);
    for (int step = 0; step < 60; ++step, ++steps) {
      const Group g = Group(rng() % 3);
      const size_t action = rng() % Actions(g).size();
      const size_t slot = std::min<size_t>(rng() % 3, e.Keys(g, action).count);
      const int op = int(rng() % 10);
      if (op < 7) {
        const uint8_t key = pool[rng() % std::size(pool)];
        const auto check = e.Try(g, action, slot, key);
        if (check.verdict == BindingsEditor::Verdict::kTake || check.verdict == BindingsEditor::Verdict::kClash) {
          e.Take(g, action, slot, key);
        }
      } else if (op < 9) {
        e.Clear(g, action, slot);
      } else {
        e.Reset(g, action);
      }
      if (!NeedsKeyKept(e) || !RoundTrip(e)) {
        if (++bad < 5) std::printf("  run %d step %d\n", run, step);
      }
    }
  }
  std::printf("random edits: %d steps, %d bad\n", steps, bad);
  Check(bad == 0, "random edits: every step keyed and round-tripped");
}

}  // namespace

int main() {
  TestLabelsAndRows();
  TestCapture();
  TestEditor();
  TestLockOut();
  TestCamerasAndKept();
  TestRandomRoundTrips();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
