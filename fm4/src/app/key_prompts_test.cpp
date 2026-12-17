// The unit test of the prompts that follow the key bindings (app\key_prompts.h, app\key_caps.h).
//
//   fm4_key_prompts_test [<art folder's prompts\> [<out folder> [<FM4's fonts folder> <repository>]]]
//
// (the KEYBOARD + MOUSE page's race list and HOW TO PLAY's card, app\binding_pictures.h: when
// each shows, their rows from the bindings; with the fonts folder - a_vector_aa.dt from the game's Fonts.zip - and
// the repository, they are drawn and checked cell by cell, and written to the out folder.)
//
// Without arguments, the composer's logic: the pictures each set shows by control, the CONTROLLER page's layouts,
// the keyboard's layout, the words, when to compose again. With the art folder: also the pictures themselves - every
// picture of the four sets composed from the cap library (prompts\keycaps\) on the default keys comes whole from it
// and is byte for byte what the sets held (their hash, recorded while the sets were still in the art folder,
// the identity check), and the rebound cases draw. With an out folder: the rebound cases' pictures written
// there as PNGs (for a look).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include "app/binding_pictures.h"
#include "app/drive_layout.h"
#include "app/game_font.h"
#include "app/key_bindings.h"
#include "app/key_caps.h"
#include "app/key_prompts.h"

namespace {

namespace kp = fm4::keyboard_pad;
namespace pr = fm4::key_prompts;
using kp::Slot;
using pr::Picture;
using pr::Recipe;
using pr::Set;

int g_failed = 0, g_checks = 0;
void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

kp::BindingSet Rebound(const char* menu, const char* race = "", const char* camera = "") {
  kp::Overrides o;
  kp::ParseOverrides(kp::Group::kMenus, menu, &o);
  kp::ParseOverrides(kp::Group::kRace, race, &o);
  kp::ParseOverrides(kp::Group::kCameras, camera, &o);
  return kp::BindingSet(std::move(o));
}

uint8_t K(const char* name) { return *kp::ParseKey(name); }

bool IsKey(const Recipe& r, uint8_t key) { return r.kind == Recipe::Kind::kKey && r.keys == std::vector<uint8_t>{key}; }
bool IsCluster(const Recipe& r, std::vector<uint8_t> keys) {
  return r.kind == Recipe::Kind::kCluster && r.keys == keys;
}

// A layout's driving binds as sub_824098E0 + sub_823E6388 make them
// (the columns read off \ table): A, B, X, Y, LB, RB, LT, RT by action.
std::vector<kp::DriveBind> LayoutBinds(uint8_t a, uint8_t b, uint8_t x, uint8_t y, uint8_t lb, uint8_t rb, uint8_t lt,
                                       uint8_t rt) {
  namespace d = kp::drive;
  namespace c = kp::control;
  return {{a, c::kA},           {b, c::kB},          {x, c::kX},           {y, c::kY},
          {lb, c::kLb},         {rb, c::kRb},        {lt, c::kLt},         {rt, c::kRt},
          {d::kLookForward, c::kRightUp},  {d::kLookBack, c::kRightDown}, {d::kLookLeft, c::kRightLeft},
          {d::kLookRight, c::kRightRight}, {d::kTelemetry, c::kDpadUp},   {d::kTelemetry, c::kDpadDown},
          {d::kCamera, c::kBack},          {d::kHeatDamage, c::kRightThumb}, {d::kSteer, c::kLeftX}};
}

void TestDefaults() {
  const pr::Sources s;
  using namespace kp::key;
  // The menus: FM2023's menu keys, as the set.
  auto m = pr::RecipesOf(Set::kMenus, s);
  Check(IsKey(m[size_t(Picture::kA)], kEnter) && IsKey(m[size_t(Picture::kB)], kEscape), "menus: Enter, Esc");
  Check(IsKey(m[size_t(Picture::kX)], 'F') && IsKey(m[size_t(Picture::kY)], 'R') &&
            IsKey(m[size_t(Picture::kStart)], 'V') && IsKey(m[size_t(Picture::kBack)], 'C'),
        "menus: F R V C");
  Check(IsKey(m[size_t(Picture::kLt)], kMinus) && IsKey(m[size_t(Picture::kRt)], kEquals) &&
            IsKey(m[size_t(Picture::kRb)], kRightBracket) && IsKey(m[size_t(Picture::kLb)], kLeftBracket),
        "menus: - = ] [");
  Check(IsCluster(m[size_t(Picture::kLs)], {'W', 'A', 'S', 'D'}), "menus: W / A S D");
  Check(IsCluster(m[size_t(Picture::kRs)], {'I', 'J', 'K', 'L'}), "menus: I / J K L (not Page Up, LIST UP's)");
  Check(IsCluster(m[size_t(Picture::kDpad)], {kUp, kLeft, kDown, kRight}), "menus: the arrows");
  Check(IsCluster(m[size_t(Picture::kDpadLr)], {kLeft, kRight}), "menus: left / right arrows");
  Check(IsKey(m[size_t(Picture::kHudDpadLeft)], kLeft) && m[size_t(Picture::kHudDpadLeft)].canvas == pr::Canvas::kHud76,
        "menus: HUD left");
  Check(IsCluster(m[size_t(Picture::kHudDpadUpDown)], {kUp, kDown}), "menus: HUD up / down");
  Check(IsKey(m[size_t(Picture::kTabLb)], kLeftBracket) && m[size_t(Picture::kTabLbLit)].lit &&
            IsKey(m[size_t(Picture::kTabRbLit)], kRightBracket) && m[size_t(Picture::kTabRbLit)].tab == 1,
        "menus: tabs [ ]");
  Check(IsKey(m[size_t(Picture::kLongA)], kEnter) && m[size_t(Picture::kLongA)].canvas == pr::Canvas::kWide,
        "menus: the long A is Enter");
  // A numpad race.
  auto r = pr::RecipesOf(Set::kRace, s);
  Check(IsKey(r[size_t(Picture::kA)], Numpad(0)) && IsKey(r[size_t(Picture::kB)], Numpad(9)) &&
            IsKey(r[size_t(Picture::kX)], Numpad(7)) && IsKey(r[size_t(Picture::kY)], 'R'),
        "race: Num 0, Num 9, Num 7, R");
  Check(IsKey(r[size_t(Picture::kStart)], kEscape) && IsKey(r[size_t(Picture::kBack)], kTab) &&
            IsKey(r[size_t(Picture::kLt)], 'S') && IsKey(r[size_t(Picture::kRt)], 'W') &&
            IsKey(r[size_t(Picture::kRb)], Numpad(2)) && IsKey(r[size_t(Picture::kLb)], Numpad(8)),
        "race: Esc Tab S W Num 2 Num 8");
  Check(IsCluster(r[size_t(Picture::kLs)], {'A', 'D'}), "race: A D");
  Check(IsCluster(r[size_t(Picture::kRs)], {Numpad(4), Numpad(2), Numpad(6)}), "race: NUM 4 2 6");
  Check(IsCluster(r[size_t(Picture::kDpad)], {kUp, kDown}), "race: telemetry up / down");
  Check(IsCluster(r[size_t(Picture::kDpadLr)], {kLeft, kRight}), "race: D-pad left / right, the menus'");
  Check(IsKey(r[size_t(Picture::kHudDpadLeft)], kLeft), "race: HUD left, the menus'");
  Check(IsKey(r[size_t(Picture::kTabLb)], kLeftBracket), "race: tabs, the menus'");
  Check(IsKey(r[size_t(Picture::kLongA)], Numpad(0)), "race: the long A is Num 0");
  // The no-numpad race.
  auto n = pr::RecipesOf(Set::kRaceNoNumpad, s);
  Check(IsKey(n[size_t(Picture::kA)], kSpace) && IsKey(n[size_t(Picture::kB)], kPageDown) &&
            IsKey(n[size_t(Picture::kX)], kPageUp) && IsKey(n[size_t(Picture::kBack)], kEnter) &&
            IsKey(n[size_t(Picture::kRb)], kDown) && IsKey(n[size_t(Picture::kLb)], kShift),
        "no numpad: Space PgDn PgUp Enter Down Shift");
  Check(IsCluster(n[size_t(Picture::kRs)], {kUp, kLeft, kDown, kRight}), "no numpad: the arrows look");
  Check(IsKey(n[size_t(Picture::kDpad)], 'T') && IsKey(n[size_t(Picture::kHudDpadUpDown)], 'T'), "no numpad: T");
  // The free cameras.
  auto c = pr::RecipesOf(Set::kCamera, s);
  Check(IsKey(c[size_t(Picture::kLt)], kPageDown) && IsKey(c[size_t(Picture::kRt)], kPageUp), "camera: PgDn PgUp");
  Check(IsCluster(c[size_t(Picture::kDpad)], {'Z', 'X'}) && IsCluster(c[size_t(Picture::kDpadLr)], {'Q', 'E'}),
        "camera: Z X, Q E");
  Check(IsCluster(c[size_t(Picture::kLs)], {'W', 'A', 'S', 'D'}) && IsKey(c[size_t(Picture::kA)], kEnter),
        "camera: the menus' keys it leaves");
  Check(IsKey(c[size_t(Picture::kHudDpadLeft)], kLeft) && IsCluster(c[size_t(Picture::kHudDpadUpDown)], {kUp, kDown}),
        "camera: the HUD's D-pads, the menus'");
}

void TestRebound() {
  using namespace kp::key;
  // A on Space, B on Shift: the long A is Space; Shift on a square.
  kp::BindingSet ab = Rebound("a=Space;b=Shift");
  pr::Sources s{&ab};
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kA, s), kSpace) &&
            IsKey(pr::RecipeOf(Set::kMenus, Picture::kLongA, s), kSpace),
        "A on Space");
  Check(pr::FaceOf(kSpace).long_key && pr::FaceOf(kShift).long_key && !pr::FaceOf('W').long_key, "long keys");
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kB, s), kShift), "B on Shift");
  Check(IsKey(pr::RecipeOf(Set::kCamera, Picture::kB, s), kShift), "B on Shift in a free camera too");
  // The stick on I J K L and on the arrows.
  kp::BindingSet ijkl = Rebound("ls_up=I;ls_left=J;ls_down=K;ls_right=L");
  Check(IsCluster(pr::RecipeOf(Set::kMenus, Picture::kLs, {&ijkl}), {'I', 'J', 'K', 'L'}), "the left stick on I J K L");
  Check(pr::ClusterId({'I', 'J', 'K', 'L'}) == "cl4:c49.c4A.c4B.c4C", "its library name");
  // (The D-pad must keep a key: on the arrows alone the lock-out gives them back to it, so it moves first.)
  kp::BindingSet arrows =
      Rebound("ls_up=Up;ls_left=Left;ls_down=Down;ls_right=Right;dpad_up=T;dpad_left=F;dpad_down=G;dpad_right=H");
  Check(IsCluster(pr::RecipeOf(Set::kMenus, Picture::kLs, {&arrows}), {kUp, kLeft, kDown, kRight}),
        "the left stick on the arrows");
  Check(IsCluster(pr::RecipeOf(Set::kMenus, Picture::kDpad, {&arrows}), {'T', 'F', 'G', 'H'}),
        "the D-pad on T / F G H");
  kp::BindingSet locked = Rebound("ls_up=Up;ls_left=Left;ls_down=Down;ls_right=Right");
  Check(pr::RecipeOf(Set::kMenus, Picture::kLs, {&locked}).kind == Recipe::Kind::kEmpty,
        "the arrows alone: the D-pad keeps them (lock-out), the stick has none");
  Check(pr::ClusterId({kUp, kLeft, kDown, kRight}) == "cl4:up.left.down.right", "the arrows' library name");
  // A mouse button on X; a long key on a trigger.
  kp::BindingSet mouse = Rebound("x=MMB;rt=Space");
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kX, {&mouse}), kMiddleMouse) && pr::FaceOf(kMiddleMouse).id == "mmb",
        "the middle mouse button on X");
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kRt, {&mouse}), kSpace), "Space on RT (its short word)");
  kp::BindingSet gas = Rebound("", "accelerate=Space");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kRt, {&gas}), kSpace), "the race's RT: gas on Space");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kA, {&gas}), Numpad(0)), "Num 0 still the handbrake (A)");
  // The no-numpad race takes its own keys; a race's left stick its steering.
  kp::BindingSet steer = Rebound("", "steer_left=J;steer_right=L");
  Check(IsCluster(pr::RecipeOf(Set::kRace, Picture::kLs, {&steer}), {'J', 'L'}) &&
            IsCluster(pr::RecipeOf(Set::kRaceNoNumpad, Picture::kLs, {&steer}), {'J', 'L'}),
        "steering on J and L in both races");
  // A free camera: its own key wins; a key it takes leaves the menus' control there.
  kp::BindingSet cam = Rebound("", "", "zoom_in=W");
  Check(IsCluster(pr::RecipeOf(Set::kCamera, Picture::kDpad, {&cam}), {'W', 'X'}), "camera: zoom in on W");
  Check(IsCluster(pr::RecipeOf(Set::kCamera, Picture::kLs, {&cam}), {'A', 'S', 'D'}),
        "camera: W leaves MOVE FORWARD there (a three-key cluster)");
  Check(IsCluster(pr::RecipeOf(Set::kMenus, Picture::kLs, {&cam}), {'W', 'A', 'S', 'D'}), "the menus keep W");
  // The side buttons and the wheel - mouse pictures on squares, whole words on wide keys and in
  // sentences.
  Check(pr::FaceOf(kMouseBack).id == "mouse_back" && pr::FaceOf(kMouseForward).id == "mouse_forward" &&
            pr::FaceOf(kWheelUp).id == "wheel_up" && pr::FaceOf(kWheelDown).id == "wheel_down",
        "the side buttons' and the wheel's faces");
  Check(pr::FaceOf(kMouseForward).kind == pr::Face::Kind::kMouse && pr::FaceOf(kMouseForward).long_key &&
            pr::FaceOf(kMouseForward).wide_text == U"MOUSE FORWARD" && pr::FaceOf(kWheelDown).wide_text == U"WHEEL DOWN",
        "their wide keys' whole words");
  Check(pr::WordOf(kMouseBack, false) == "Mouse Back" && pr::WordOf(kWheelUp, true) == "WHEEL UP",
        "their words in a sentence");
  kp::BindingSet wheel = Rebound("a=WheelDown,Return", "handbrake=X1;camera=WheelUp");
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kA, {&wheel}), kWheelDown) &&
            IsKey(pr::RecipeOf(Set::kMenus, Picture::kLongA, {&wheel}), kWheelDown),
        "A on the wheel down");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kA, {&wheel}), kMouseBack), "the race's A: the handbrake on X1");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kBack, {&wheel}), kWheelUp), "the race's BACK: CHANGE VIEW on the wheel");
  // An unbound control: an empty picture.
  kp::BindingSet none = Rebound("x=");
  Check(pr::RecipeOf(Set::kMenus, Picture::kX, {&none}).kind == Recipe::Kind::kEmpty, "X without a key: empty");
}

void TestControllerLayouts() {
  namespace d = kp::drive;
  using namespace kp::key;
  // Layout 2: A shift down, B handbrake, X shift up.
  const kp::RaceLayout two = kp::BuildRaceLayout(
      LayoutBinds(d::kShiftDown, d::kHandbrake, d::kShiftUp, d::kRewind, d::kClutch, d::kLookStraightBack, d::kBrake,
                  d::kGas));
  pr::Sources s;
  s.race_layout = &two;
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kA, s), Numpad(7)), "layout 2: A shows SHIFT DOWN's Num 7");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kB, s), Numpad(0)), "layout 2: B shows the handbrake's Num 0");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kX, s), Numpad(9)), "layout 2: X shows SHIFT UP's Num 9");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kLongA, s), Numpad(7)), "layout 2: the long A Num 7 (square)");
  Check(IsKey(pr::RecipeOf(Set::kRaceNoNumpad, Picture::kA, s), kPageUp), "layout 2, no numpad: A is Page Up");
  Check(IsKey(pr::RecipeOf(Set::kMenus, Picture::kA, s), kEnter), "the menus: no layout");
  // Layout 13: LT gas, RT brake.
  const kp::RaceLayout thirteen = kp::BuildRaceLayout(
      LayoutBinds(d::kHandbrake, d::kShiftUp, d::kShiftDown, d::kRewind, d::kLookStraightBack, d::kClutch, d::kGas,
                  d::kBrake));
  s.race_layout = &thirteen;
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kRt, s), 'S') && IsKey(pr::RecipeOf(Set::kRace, Picture::kLt, s), 'W'),
        "layout 13: RT shows BRAKE's S, LT GAS's W");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kRb, s), Numpad(8)) &&
            IsKey(pr::RecipeOf(Set::kRace, Picture::kLb, s), Numpad(2)),
        "layout 13: RB the clutch's Num 8, LB LOOK STRAIGHT BACK's Num 2");
  // A layout with no LOOK FORWARD on the right stick (layout 10: RS up / down = clutch / handbrake, no left / right).
  std::vector<kp::DriveBind> ten = LayoutBinds(d::kLookBack, d::kLookRight, d::kLookLeft, d::kRewind, d::kShiftDown,
                                               d::kShiftUp, d::kBrake, d::kGas);
  ten.erase(std::remove_if(ten.begin(), ten.end(),
                           [](const kp::DriveBind& b) {
                             return b.control == kp::control::kRightUp || b.control == kp::control::kRightDown ||
                                    b.control == kp::control::kRightLeft || b.control == kp::control::kRightRight;
                           }),
            ten.end());
  ten.push_back({d::kClutch, kp::control::kRightUp});
  ten.push_back({d::kHandbrake, kp::control::kRightDown});
  const kp::RaceLayout l10 = kp::BuildRaceLayout(ten);
  s.race_layout = &l10;
  const Recipe rs = pr::RecipeOf(Set::kRaceNoNumpad, Picture::kRs, s);
  Check(IsCluster(rs, {kShift, kSpace}), "layout 10: the right stick's clutch / handbrake, its sides without a key");
  Check(IsKey(pr::RecipeOf(Set::kRace, Picture::kA, s), Numpad(2)), "layout 10: A is LOOK BACK's Num 2");
}

char32_t Azerty(uint8_t key) {
  switch (key) {
    case 'W': return U'Z';
    case 'Z': return U'W';
    case 'Q': return U'A';
    case 'A': return U'Q';
    case 0xBA: return U'M';  // ; -> M
    case '2': return U'É';  // a letter the library has not got
    default: return 0;
  }
}

void TestLabels() {
  const pr::CharLabels azerty = Azerty;
  Check(pr::FaceOf('W', azerty).id == "c5A" && pr::FaceOf('W', azerty).text == U"Z", "AZERTY: the W key reads Z");
  Check(pr::FaceOf('W').id == "c57", "US: W");
  Check(pr::FaceOf(kp::key::kMinus).text == U"–" && pr::FaceOf(kp::key::kMinus).id == "c2D", "minus: a dash");
  Check(pr::FaceOf(kp::key::kEnter, azerty).id == "enter", "a named key is the same on any layout");
  Check(pr::ClusterId({'W', 'A', 'S', 'D'}, azerty) == "cl4:c5A.c51.c53.c44", "AZERTY: Z / Q S D");
  Check(pr::WordOf('W', false, azerty) == "Z" && pr::WordOf('2', false, azerty) == "\xC3\x89", "AZERTY words");
  Check(pr::WordOf(kp::key::kEnter, false) == "Enter" && pr::WordOf(kp::key::kEnter, true) == "ENTER" &&
            pr::WordOf(kp::key::kBackspace, true) == "BACKSPACE" && pr::WordOf(kp::key::kMinus, false) == "-",
        "words");
  Check(!pr::IsCharacterKey(kp::key::kEnter) && pr::IsCharacterKey(0xDE) && pr::UsCharacter(0xDE) == U'\'',
        "character keys");
}

void TestWords() {
  const pr::Sources s;
  // Every keyboard text (app\..\game\prompt_strings.cpp) from its template, on the default keys.
  struct Case {
    const char* text;
    Set set;
    const char* want;
  };
  const Case cases[] = {
      {"press {start}", Set::kMenus, "press V"},
      {"press {a} or {rt}", Set::kMenus, "press Enter or ="},
      {"or press {b}", Set::kMenus, "or press Esc"},
      {"press {ls_press} (lean out)", Set::kMenus, "press ; (lean out)"},
      {"The mouse or {rs4} can be used", Set::kMenus, "The mouse or I J K L can be used"},
      {"Press {ls_up}", Set::kMenus, "Press W"},
      {"Use {ls4}", Set::kMenus, "Use W A S D"},
      {"{DPAD_DOWN}", Set::kRace, "DOWN"},
      {"{DPAD_DOWN}", Set::kRaceNoNumpad, "BACKSPACE"},
      {"press {b} and", Set::kMenus, "press Esc and"},
      {"Press {a}", Set::kMenus, "Press Enter"},
      {"{lb}", Set::kMenus, "["},
      {"{rb}", Set::kMenus, "]"},
      {"PRESS {X}", Set::kMenus, "PRESS F"},
      {"the '{x}' key", Set::kMenus, "the 'F' key"},
      {"Press {rb}", Set::kMenus, "Press ]"},
      // The free cameras read the menus' keys they leave: the same on the templates.
      {"press {a} or {rt}", Set::kCamera, "press Enter or ="},
      {"Use {ls4}", Set::kCamera, "Use W A S D"},
  };
  for (const Case& c : cases) {
    const std::string got = pr::FillWords(c.text, c.set, s);
    Check(got == c.want, std::string("words: '") + c.text + "' -> '" + got + "', not '" + c.want + "'");
  }
  kp::BindingSet b = Rebound("a=Space;b=RMB;rt=NumpadPlus", "telemetry_down=End");
  pr::Sources r{&b};
  Check(pr::FillWords("press {a} or {rt}", Set::kMenus, r) == "press Space or Num +", "rebound: Space, Num +");
  Check(pr::FillWords("press {b} and", Set::kMenus, r) == "press Right Mouse and", "rebound: the right mouse button");
  Check(pr::FillWords("{DPAD_DOWN}", Set::kRace, r) == "END", "rebound: telemetry's exit on End");
  kp::BindingSet cam = Rebound("", "", "up=Plus");
  Check(pr::FillWords("press {a} or {rt}", Set::kCamera, {&cam}) == "press Enter or Num +",
        "camera: RT's word skips the = the camera took");
}

void TestGeneration() {
  pr::Generation g;
  pr::Stamp a{1, 0, 0};
  Check(g.Update(a) && g.value() == 1, "first: compose");
  Check(!g.Update(a) && g.value() == 1, "the same: nothing");
  Check(g.Update({2, 0, 0}) && g.value() == 2, "the bindings changed: again");
  Check(g.Update({2, 1, 0}) && g.value() == 3, "the CONTROLLER layout changed: again");
  Check(g.Update({2, 1, 5}) && g.value() == 4, "the keyboard layout changed: again");
  Check(!g.Update({2, 1, 5}), "and then nothing");
}

// ---- The race keys' pictures (app\binding_pictures.h) ----

namespace bp = fm4::binding_pictures;

std::vector<uint8_t> KeysOfRow(const bp::Row& r) { return {r.keys.keys.begin(), r.keys.keys.begin() + r.keys.count}; }

void TestBindingPictures() {
  using kp::Layout;
  const kp::BindingSet defaults(kp::Overrides{});
  // The picture while the bindings are the layout's own, the list after any rebind (a menu key too), the picture again
  // after a reset.
  Check(!bp::ShowsList(defaults, Layout::kNumpad) && !bp::ShowsList(defaults, Layout::kNoNumpad),
        "defaults: the keyboard picture in both layouts");
  Check(bp::ShowsList(Rebound("", "accelerate=W,Up"), Layout::kNumpad) &&
            bp::ShowsList(Rebound("", "accelerate=W,Up"), Layout::kNoNumpad),
        "a race key rebound: the list in both layouts");
  Check(bp::ShowsList(Rebound("x=G"), Layout::kNumpad), "a menu key rebound: the list (any key rebound)");
  Check(bp::ShowsList(Rebound("", "", "zoom_in=G"), Layout::kNoNumpad), "a camera key rebound: the list");
  Check(!bp::ShowsList(Rebound("", "accelerate=W"), Layout::kNumpad), "an override equal to the template: the picture");
  Check(!bp::ShowsList(Rebound(""), Layout::kNumpad), "reset (no override): the picture again");
  // The no-numpad layout's handbrake is Space: handbrake=Space is the layout's own there, a rebind in the numpad one.
  Check(bp::ShowsList(Rebound("", "handbrake=Space"), Layout::kNumpad) &&
            !bp::ShowsList(Rebound("", "handbrake=Space"), Layout::kNoNumpad),
        "handbrake=Space: the list with the numpad layout, the picture without");
  // GitHub issue 81: the race's mouse camera is not on the picture or in the list (MOUSE LOOK's words name
  // its key), so its key alone keeps the picture, and the list never has its row.
  Check(!bp::ShowsList(Rebound("", "mouse_camera=X1"), Layout::kNumpad) &&
            !bp::ShowsList(Rebound("", "mouse_camera="), Layout::kNoNumpad),
        "the mouse camera's key alone: the picture");
  Check(bp::ShowsList(Rebound("", "mouse_camera=X1;handbrake=Space"), Layout::kNumpad),
        "the mouse camera's key and another: the list");
  {
    const auto rows = bp::RaceList(Rebound("", "mouse_camera=X1;handbrake=Space"), Layout::kNumpad);
    bool camera_row = false;
    for (const auto& r : rows) camera_row = camera_row || std::strcmp(r.label, "MOUSE CAMERA (HOLD)") == 0;
    Check(rows.size() == 19 && !camera_row, "the list: the 19 keyboard rows, no MOUSE CAMERA row");
  }
  // The renderer's layout picture.
  Check(bp::PagePicture(false, 0, true) == -1 && bp::PagePicture(false, 1, false) == -1, "page down: nothing");
  Check(bp::PagePicture(true, 0, false) == 0 && bp::PagePicture(true, 1, false) == 1, "default keys: the pictures");
  Check(bp::PagePicture(true, 0, true) == 2 && bp::PagePicture(true, 1, true) == 3, "rebound: the lists");

  // The list's rows: the 19 RACE actions, in the table's order, their keys in force.
  const char* kLabels[] = {"GAS", "BRAKE", "STEER LEFT", "STEER RIGHT", "HANDBRAKE", "SHIFT UP", "SHIFT DOWN",
                           "CLUTCH", "CHANGE VIEW", "LOOK FORWARD", "LOOK BACK", "LOOK LEFT", "LOOK RIGHT",
                           "LOOK STRAIGHT BACK", "REWIND", "PAUSE", "TELEMETRY UP", "TELEMETRY DOWN", "HEAT DAMAGE"};
  for (Layout layout : {Layout::kNumpad, Layout::kNoNumpad}) {
    const std::vector<bp::Row> rows = bp::RaceList(defaults, layout);
    Check(rows.size() == 19 && rows.size() <= bp::kListColumns * bp::kListRowsPerColumn, "the list: 19 rows that fit");
    bool labels = rows.size() == 19, unchanged = true, keyed = true;
    for (size_t i = 0; i < rows.size() && i < 19; ++i) {
      labels = labels && std::strcmp(rows[i].label, kLabels[i]) == 0;
      unchanged = unchanged && !rows[i].changed;
      keyed = keyed && rows[i].keys == kp::TemplateKeys(kp::Group::kRace, layout, i) && rows[i].keys.count > 0;
    }
    Check(labels, "the list's labels in the table's order");
    Check(unchanged && keyed, "the defaults: every row on its template's keys, none marked");
  }
  {
    const std::vector<bp::Row> np = bp::RaceList(defaults, Layout::kNumpad);
    const std::vector<bp::Row> nn = bp::RaceList(defaults, Layout::kNoNumpad);
    Check(KeysOfRow(np[0]) == std::vector<uint8_t>{K("W")} && KeysOfRow(np[4]) == std::vector<uint8_t>{K("Numpad0")},
          "numpad: GAS W, HANDBRAKE NUM 0");
    Check(KeysOfRow(nn[4]) == std::vector<uint8_t>{K("Space")} && KeysOfRow(np[8]) == std::vector<uint8_t>{K("Tab")} &&
              KeysOfRow(nn[8]) == std::vector<uint8_t>{K("Return")},
          "no numpad: HANDBRAKE SPACE; CHANGE VIEW TAB / ENTER by layout");
  }
  {
    // Rebound keys: GAS on W and Up (Up leaves TELEMETRY UP), HANDBRAKE on Space, SHIFT UP on E, PAUSE
    // without a key.
    const kp::BindingSet b = Rebound("", "accelerate=W,Up;handbrake=Space;shift_up=E;pause=");
    const std::vector<bp::Row> rows = bp::RaceList(b, Layout::kNumpad);
    Check(KeysOfRow(rows[0]) == std::vector<uint8_t>{K("W"), K("Up")} && rows[0].changed, "rebound: GAS W, UP, marked");
    Check(KeysOfRow(rows[4]) == std::vector<uint8_t>{K("Space")} && rows[4].changed, "rebound: HANDBRAKE SPACE, marked");
    Check(KeysOfRow(rows[5]) == std::vector<uint8_t>{K("E")} && rows[5].changed, "rebound: SHIFT UP E, marked");
    Check(rows[15].keys.count == 0 && rows[15].changed, "rebound: PAUSE without a key (UNBOUND), marked");
    Check(!rows[16].keys.Has(K("Up")) && rows[16].keys.Has(K("T")) && rows[16].changed,
          "rebound: TELEMETRY UP lost Up to GAS, keeps T, marked");
    size_t marked = 0;
    for (const bp::Row& r : rows) marked += r.changed;
    Check(marked == 5, "rebound: five rows marked (GAS, HANDBRAKE, SHIFT UP, PAUSE, TELEMETRY UP)");
    Check(!rows[1].changed && KeysOfRow(rows[1]) == std::vector<uint8_t>{K("S")}, "rebound: BRAKE untouched");
  }

  // HOW TO PLAY's card: six rows, in the page's order, from the bindings and the layout.
  auto card_keys = [](const bp::CardRow& r) { return r.keys; };
  for (Layout layout : {Layout::kNumpad, Layout::kNoNumpad}) {
    const auto card = bp::Card(defaults, layout);
    const char* kRows[] = {"GAS", "BRAKE", "STEERING", "HANDBRAKE", "CHANGE VIEW", "REWIND"};
    bool names = true, unchanged = true;
    for (size_t i = 0; i < bp::kCardRows; ++i) {
      names = names && std::strcmp(card[i].label, kRows[i]) == 0;
      unchanged = unchanged && !card[i].changed;
    }
    Check(names && unchanged, "the card: six rows GAS ... REWIND, none marked on the defaults");
    Check(card_keys(card[0]) == std::vector<uint8_t>{K("W")} && card_keys(card[1]) == std::vector<uint8_t>{K("S")} &&
              card_keys(card[2]) == std::vector<uint8_t>{K("A"), K("D")} &&
              card_keys(card[5]) == std::vector<uint8_t>{K("R")},
          "the card on the defaults: W, S, A D, R");
    if (layout == Layout::kNumpad) {
      Check(card_keys(card[3]) == std::vector<uint8_t>{K("Numpad0")} &&
                card_keys(card[4]) == std::vector<uint8_t>{K("Tab")},
            "the card, numpad: HANDBRAKE NUM 0, CHANGE VIEW TAB (the picture's keys)");
    } else {
      Check(card_keys(card[3]) == std::vector<uint8_t>{K("Space")} &&
                card_keys(card[4]) == std::vector<uint8_t>{K("Return")},
            "the card, no numpad: HANDBRAKE SPACE, CHANGE VIEW ENTER");
    }
  }
  {
    const auto card = bp::Card(Rebound("", "accelerate=W,Up;handbrake=Space;steer_left=A,Left;steer_right=D,Right;"
                                           "rewind=;camera=C"),
                               Layout::kNumpad);
    Check(card_keys(card[0]) == std::vector<uint8_t>{K("W"), K("Up")} && card[0].changed, "card: GAS W, UP");
    Check(card_keys(card[2]) == std::vector<uint8_t>{K("A"), K("D"), K("Left"), K("Right")} && card[2].changed,
          "card: STEERING in pairs, A D LEFT RIGHT");
    Check(card_keys(card[3]) == std::vector<uint8_t>{K("Space")} && card[3].changed, "card: HANDBRAKE SPACE");
    Check(card_keys(card[4]) == std::vector<uint8_t>{K("C")} && card[4].changed, "card: CHANGE VIEW C");
    Check(card[5].keys.empty() && card[5].changed, "card: REWIND without a key");
    Check(!card[1].changed, "card: BRAKE untouched");
  }
  // The card's rows on the page: 64-unit rows centred on the pad picture's middle (367).
  Check(std::abs(bp::CardRowY(0) - 207.0f) < 0.01f && std::abs(bp::CardRowY(5) - 527.0f) < 0.01f,
        "the card's rows at 207 ... 527 units");
}

// ---- With the art folder ----

bool ReadPng(const std::filesystem::path& path, fm4::key_caps::Image* out) {
  int w = 0, h = 0, n = 0;
  stbi_uc* p = stbi_load(path.string().c_str(), &w, &h, &n, 4);
  if (!p) return false;
  out->width = uint32_t(w);
  out->height = uint32_t(h);
  out->rgba.assign(p, p + size_t(w) * h * 4);
  stbi_image_free(p);
  return true;
}

// A PNG of stored (uncompressed) deflate blocks: enough for a look.
uint32_t Crc(const uint8_t* p, size_t n, uint32_t crc = 0xFFFFFFFFu) {
  for (size_t i = 0; i < n; ++i) {
    crc ^= p[i];
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return crc;
}
void WritePng(const std::filesystem::path& path, const fm4::key_caps::Image& im) {
  std::vector<uint8_t> raw;
  for (uint32_t y = 0; y < im.height; ++y) {
    raw.push_back(0);
    raw.insert(raw.end(), im.rgba.begin() + size_t(y) * im.width * 4, im.rgba.begin() + size_t(y + 1) * im.width * 4);
  }
  std::vector<uint8_t> z = {0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
  for (size_t at = 0; at < raw.size() || at == 0;) {
    const size_t n = std::min<size_t>(65535, raw.size() - at);
    z.push_back(at + n >= raw.size() ? 1 : 0);
    z.push_back(uint8_t(n));
    z.push_back(uint8_t(n >> 8));
    z.push_back(uint8_t(~n));
    z.push_back(uint8_t(~n >> 8));
    z.insert(z.end(), raw.begin() + at, raw.begin() + at + n);
    at += n;
    if (n == 0) break;
  }
  const uint32_t adler = (b << 16) | a;
  for (int s = 24; s >= 0; s -= 8) z.push_back(uint8_t(adler >> s));
  std::ofstream f(path, std::ios::binary);
  auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
    const uint8_t len[4] = {uint8_t(data.size() >> 24), uint8_t(data.size() >> 16), uint8_t(data.size() >> 8),
                            uint8_t(data.size())};
    f.write(reinterpret_cast<const char*>(len), 4);
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), data.begin(), data.end());
    f.write(reinterpret_cast<const char*>(body.data()), std::streamsize(body.size()));
    const uint32_t crc = ~Crc(body.data(), body.size());
    const uint8_t c[4] = {uint8_t(crc >> 24), uint8_t(crc >> 16), uint8_t(crc >> 8), uint8_t(crc)};
    f.write(reinterpret_cast<const char*>(c), 4);
  };
  static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  f.write(reinterpret_cast<const char*>(kSig), 8);
  std::vector<uint8_t> ihdr = {uint8_t(im.width >> 24), uint8_t(im.width >> 16), uint8_t(im.width >> 8),
                               uint8_t(im.width),       uint8_t(im.height >> 24), uint8_t(im.height >> 16),
                               uint8_t(im.height >> 8), uint8_t(im.height),       8, 6, 0, 0, 0};
  chunk("IHDR", ihdr);
  chunk("IDAT", z);
  chunk("IEND", {});
}

void TestArt(const std::filesystem::path& prompts, const std::filesystem::path& out) {
  fm4::key_caps::Image atlas;
  std::ifstream index_file(prompts / "keycaps" / "keycaps.txt", std::ios::binary);
  std::stringstream index;
  index << index_file.rdbuf();
  fm4::key_caps::Library lib;
  Check(ReadPng(prompts / "keycaps" / "keycaps.png", &atlas) && lib.Load(atlas, index.str()), "the cap library reads");
  std::printf("the cap library: %zu pictures\n", lib.size());
  // The default keys: every picture of the four sets whole from the library, and all of them together
  // byte for byte the (the sets are retired from the art folder; their pictures' hash, FNV-1a 64 over
  // each picture's width, height and pixels in set and picture order, recorded from them).
  constexpr uint64_t kSets130 = 0x065A662D49DCABCCULL;  // the 84 PNGs of prompts\keyboard*\
  uint64_t hash = 0xCBF29CE484222325ull;
  auto mix = [&hash](const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 0x100000001B3ull;
  };
  size_t whole_count = 0, total = 0;
  for (size_t set = 0; set < pr::kSetCount; ++set) {
    for (size_t p = 0; p < pr::kPictureCount; ++p) {
      ++total;
      bool whole = false;
      const fm4::key_caps::Image got = fm4::key_caps::Draw(lib, pr::RecipeOf(Set(set), Picture(p), {}), nullptr, &whole);
      whole_count += whole;
      Check(whole, std::string("default picture ") + pr::SetName(Set(set)) + "\\" + pr::PictureFile(Picture(p)) +
                       " comes whole from the library");
      const uint32_t size[2] = {got.width, got.height};
      mix(reinterpret_cast<const uint8_t*>(size), sizeof(size));
      mix(got.rgba.data(), got.rgba.size());
    }
  }
  std::printf("default pictures whole from the library: %zu of %zu; their hash %016llX\n", whole_count, total,
              static_cast<unsigned long long>(hash));
  Check(hash == kSets130, "the default pictures are the (the recorded hash)");
  // What a change of the keys costs on the CPU: every picture of the four sets composed (the game does this once per
  // change), on the default keys (all from the library) and with a cluster and a tab drawn in Inter.
  for (const char* menu : {"", "ls_up=T;ls_left=F;ls_down=G;ls_right=H;lb=Q"}) {
    kp::BindingSet b = Rebound(menu);
    const auto start = std::chrono::steady_clock::now();
    for (size_t set = 0; set < pr::kSetCount; ++set) {
      for (const Recipe& r : pr::RecipesOf(Set(set), {&b})) (void)fm4::key_caps::Draw(lib, r, nullptr);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("composing all %zu pictures (%s): %.2f ms\n", pr::kSetCount * pr::kPictureCount,
                *menu ? "a cluster and tab labels drawn in Inter" : "the default keys", ms);
  }
  Check(total == pr::kSetCount * pr::kPictureCount, "the four sets' pictures all compared");
  // Rebound cases draw (the library or Inter) and have the right shapes.
  struct Shot {
    const char* name;
    kp::BindingSet bindings;
    Set set;
    Picture picture;
    pr::CharLabels labels;
  };
  using namespace kp::key;
  std::vector<Shot> shots;
  shots.push_back({"a_on_space_wide", Rebound("a=Space"), Set::kMenus, Picture::kLongA, nullptr});
  shots.push_back({"b_on_shift", Rebound("b=Shift"), Set::kMenus, Picture::kB, nullptr});
  shots.push_back({"ls_on_ijkl", Rebound("ls_up=I;ls_left=J;ls_down=K;ls_right=L"), Set::kMenus, Picture::kLs, nullptr});
  shots.push_back({"ls_on_arrows",
                   Rebound("ls_up=Up;ls_left=Left;ls_down=Down;ls_right=Right;dpad_up=T;dpad_left=F;dpad_down=G;"
                           "dpad_right=H"),
                   Set::kMenus, Picture::kLs, nullptr});
  shots.push_back({"dpad_on_tfgh",
                   Rebound("ls_up=Up;ls_left=Left;ls_down=Down;ls_right=Right;dpad_up=T;dpad_left=F;dpad_down=G;"
                           "dpad_right=H"),
                   Set::kMenus, Picture::kDpad, nullptr});
  shots.push_back({"x_on_mmb", Rebound("x=MMB"), Set::kMenus, Picture::kX, nullptr});
  shots.push_back({"rt_on_space", Rebound("", "accelerate=Space"), Set::kRace, Picture::kRt, nullptr});
  shots.push_back({"steer_jl", Rebound("", "steer_left=J;steer_right=L"), Set::kRace, Picture::kLs, nullptr});
  shots.push_back({"ls_tfgh_drawn", Rebound("ls_up=T;ls_left=F;ls_down=G;ls_right=H"), Set::kMenus, Picture::kLs,
                   nullptr});
  shots.push_back({"azerty_ls", kp::BindingSet(kp::Overrides()), Set::kMenus, Picture::kLs, Azerty});
  shots.push_back({"azerty_e_acute", Rebound("x=2"), Set::kMenus, Picture::kX, Azerty});
  shots.push_back({"tab_on_q", Rebound("lb=Q"), Set::kMenus, Picture::kTabLbLit, nullptr});
  shots.push_back({"hud_left_on_j", Rebound("dpad_left=J"), Set::kMenus, Picture::kHudDpadLeft, nullptr});
  shots.push_back({"x_unbound", Rebound("x="), Set::kMenus, Picture::kX, nullptr});
  // The side buttons and the wheel, from the library whole.
  const size_t first_mouse = shots.size();
  shots.push_back({"race_a_on_x1", Rebound("", "handbrake=X1"), Set::kRace, Picture::kA, nullptr});
  shots.push_back({"race_x_on_x2", Rebound("", "shift_down=X2"), Set::kRace, Picture::kX, nullptr});
  shots.push_back({"race_back_on_wheel_up", Rebound("", "camera=WheelUp"), Set::kRace, Picture::kBack, nullptr});
  shots.push_back({"y_on_wheel_down", Rebound("y=WheelDown"), Set::kMenus, Picture::kY, nullptr});
  shots.push_back({"long_a_on_wheel_down", Rebound("a=WheelDown,Return"), Set::kMenus, Picture::kLongA, nullptr});
  shots.push_back({"long_a_on_x2", Rebound("a=X2,Return"), Set::kMenus, Picture::kLongA, nullptr});
  for (size_t i = 0; i < shots.size(); ++i) {
    const Shot& s = shots[i];
    bool whole = false;
    const fm4::key_caps::Image im =
        fm4::key_caps::Draw(lib, pr::RecipeOf(s.set, s.picture, {&s.bindings}), s.labels, &whole);
    bool ink = false;
    for (size_t p = 3; p < im.rgba.size(); p += 4) ink = ink || im.rgba[p] > 0;
    Check(im.width > 0 && ink, std::string("drawn: ") + s.name);
    if (i >= first_mouse) Check(whole, std::string("from the library whole: ") + s.name);
    if (!out.empty()) WritePng(out / (std::string(s.name) + ".png"), im);
  }
  {
    kp::BindingSet x2 = Rebound("a=X2,Return");
    const fm4::key_caps::Image w = fm4::key_caps::Draw(lib, pr::RecipeOf(Set::kMenus, Picture::kLongA, {&x2}), nullptr);
    const fm4::key_caps::Image sq = fm4::key_caps::Draw(lib, pr::RecipeOf(Set::kMenus, Picture::kA, {&x2}), nullptr);
    Check(w.width == 400 && w.height == 128 && sq.width == 128 && sq.height == 128,
          "A on X2: the wide MOUSE FORWARD (400x128), the square its picture");
    // The KEY BINDINGS screen's slots are 90 units apart for a 22-unit cap face: every wide key fits in one, with
    // room for the next slot's frame.
    for (uint8_t k : {kMouseBack, kMouseForward, kWheelUp, kWheelDown}) {
      const fm4::key_caps::Image c = fm4::key_caps::KeyCap(lib, k, true, nullptr);
      Check(c.height == 128 && (float(c.width) - 32.0f) * 22.0f / 96.0f <= 85.0f, "a mouse key's wide cap fits a slot");
    }
  }
  // A long key on A is a wide key; on a square, its short word.
  kp::BindingSet ab = Rebound("a=Space");
  const fm4::key_caps::Image wide = fm4::key_caps::Draw(lib, pr::RecipeOf(Set::kMenus, Picture::kLongA, {&ab}), nullptr);
  Check(wide.width == 384 && wide.height == 128, "A on Space: the wide SPACE (384x128)");
  const fm4::key_caps::Image cap = fm4::key_caps::KeyCap(lib, 'Q', false, nullptr);
  Check(cap.width == 128 && cap.height == 128, "a square cap");
  // The library's names and the composer's agree for every key that has one.
  for (int k = 1; k < 256; ++k) {
    const std::string_view name = kp::KeyName(uint8_t(k));
    if (name.empty() || kp::Reserved(uint8_t(k)) || name == "Alt") continue;
    const pr::Face f = pr::FaceOf(uint8_t(k));
    Check(lib.Find("sq:" + f.id) != nullptr, std::string("the library has ") + std::string(name) + " (sq:" + f.id + ")");
    if (f.long_key) Check(lib.Find("wide:" + f.id) != nullptr, std::string("the library's wide ") + std::string(name));
  }
}

// The race keys' pictures drawn with the cap library and FM4's font A (a_vector_aa.dt, read from
// a folder: the game's Fonts.zip's file). With an out folder: the lists and cards as PNGs, for the offline pictures.
// The list's look is the KEYBOARD + MOUSE picture's (gpu\kbm_keyboard_labels.inc, read here as text).
bool Ink(const fm4::key_caps::Image& im, int x0, int y0, int x1, int y1, bool red_only = false) {
  for (int y = std::max(0, y0); y < std::min(int(im.height), y1); ++y) {
    for (int x = std::max(0, x0); x < std::min(int(im.width), x1); ++x) {
      const uint8_t* p = &im.rgba[(size_t(y) * im.width + x) * 4];
      if (p[3] < 128) continue;
      if (!red_only || (p[0] > 150 && p[1] < 90 && p[2] < 70)) return true;
    }
  }
  return false;
}

void TestBindingArt(const std::filesystem::path& prompts, const std::filesystem::path& fonts,
                    const std::filesystem::path& repo, const std::filesystem::path& out) {
  fm4::key_caps::Image atlas;
  std::ifstream index_file(prompts / "keycaps" / "keycaps.txt", std::ios::binary);
  std::stringstream index;
  index << index_file.rdbuf();
  fm4::key_caps::Library lib;
  if (!ReadPng(prompts / "keycaps" / "keycaps.png", &atlas) || !lib.Load(atlas, index.str())) {
    Check(false, "the cap library reads (for the race keys' pictures)");
    return;
  }
  std::ifstream font_file(fonts / "a_vector_aa.dt", std::ios::binary);
  const std::vector<uint8_t> font_bytes((std::istreambuf_iterator<char>(font_file)), std::istreambuf_iterator<char>());
  const auto font = fm4::game_font::Load(font_bytes);
  Check(font != nullptr, "FM4's font A reads");
  if (!font) return;
  // The picture's size and look from the generated table.
  bp::ListLook look;
  {
    std::ifstream inc(repo / "fm4" / "src" / "gpu" / "kbm_keyboard_labels.inc");
    std::stringstream text;
    text << inc.rdbuf();
    const std::string s = text.str();
    auto number = [&](const char* name) {
      const size_t at = s.find(name);
      return at == std::string::npos ? 0.0 : std::strtod(s.c_str() + s.find('=', at) + 1, nullptr);
    };
    look.width = uint32_t(number("kKbmPictureWidth"));
    look.height = uint32_t(number("kKbmPictureHeight"));
    look.pixels_per_unit = float(number("kKbmPixelsPerUnit"));
    look.label_em = float(number("kKbmLabelEm"));
  }
  Check(look.width == 2559 && look.height == 873, "the list's size is the keyboard picture's (2559x873)");
  const bp::CapSource cap = [&lib](uint8_t key) { return fm4::key_caps::KeyCap(lib, key, true, nullptr); };
  struct Case {
    const char* name;
    kp::BindingSet bindings;
  };
  std::vector<Case> cases;
  cases.push_back({"defaults", kp::BindingSet(kp::Overrides{})});
  cases.push_back({"mockup", Rebound("", "handbrake=Space;shift_up=E")});
  cases.push_back({"rebound", Rebound("", "accelerate=W,Up;handbrake=Space;shift_up=E;pause=;steer_left=A,Left;"
                                          "steer_right=D,Right;camera=C")});
  cases.push_back({"long", Rebound("", "look_straight_back=Backspace,Space,Return;clutch=Shift,Control,Tab;rewind=")});
  // The side buttons and the wheel, their whole words on wide keys (three on one row too).
  cases.push_back({"mouse", Rebound("", "handbrake=X1,Space;camera=WheelUp,WheelDown,Tab;shift_up=X2;"
                                        "shift_down=MMB;look_back=X2,WheelDown,X1")});
  for (const Case& c : cases) {
    for (kp::Layout layout : {kp::Layout::kNumpad, kp::Layout::kNoNumpad}) {
      const std::string tag = std::string(c.name) + (layout == kp::Layout::kNumpad ? "-numpad" : "-nonumpad");
      const auto start = std::chrono::steady_clock::now();
      fm4::key_caps::Image list;
      const std::vector<bp::Row> rows = bp::RaceList(c.bindings, layout);
      const bool drawn = bp::DrawList(rows, font.get(), cap, look, &list);
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      Check(drawn && list.width == look.width && list.height == look.height, "the list draws at the picture's size: " + tag);
      if (!drawn) continue;
      // Every row: its words at the left of its cell, its caps (or UNBOUND in red) at the right.
      const int cw = int(list.width / bp::kListColumns), ch = int(list.height / bp::kListRowsPerColumn);
      for (size_t i = 0; i < rows.size(); ++i) {
        const int x0 = cw * int(i / bp::kListRowsPerColumn), y0 = ch * int(i % bp::kListRowsPerColumn);
        Check(Ink(list, x0 + 30, y0 + 20, x0 + cw / 3, y0 + ch - 20), tag + ": row " + rows[i].label + "'s words");
        const bool right = Ink(list, x0 + cw * 2 / 3, y0 + 15, x0 + cw - 20, y0 + ch - 15);
        Check(right, tag + ": row " + rows[i].label + "'s caps");
        if (!rows[i].keys.count) {
          Check(Ink(list, x0 + cw / 2, y0 + 15, x0 + cw - 20, y0 + ch - 15, true), tag + ": " + rows[i].label + " UNBOUND in red");
        }
        Check(Ink(list, x0, y0 + 15, x0 + 16, y0 + ch - 15, true) == rows[i].changed,
              tag + ": " + rows[i].label + (rows[i].changed ? " marked" : " not marked"));
      }
      std::printf("the list (%s): %.1f ms\n", tag.c_str(), ms);
      if (!out.empty()) WritePng(out / ("list-" + tag + ".png"), list);
      // The card.
      fm4::key_caps::Image card;
      const auto rows6 = bp::Card(c.bindings, layout);
      Check(bp::DrawCard(rows6, font.get(), cap, &card) && card.width == 640 && card.height == 1024,
            "the card draws, 640x1024 (320 x 512 units at 2): " + tag);
      if (card.width != 640) continue;
      for (size_t i = 0; i < bp::kCardRows; ++i) {
        const int cy = int(std::lround((bp::CardRowY(i) - bp::kCardTop) * 2.0f));
        const int right = int((bp::kCardCapsRight - bp::kCardLeft) * 2.0f);
        Check(Ink(card, right - 30, cy - 30, right, cy + 30), tag + ": card row " + rows6[i].label + " at the caps' column");
        Check(!Ink(card, right + 4, cy - 40, right + 30, cy + 40), tag + ": card row " + rows6[i].label + " clear of the tick");
        const int tick = int((bp::kCardTickX - bp::kCardLeft) * 2.0f);
        Check(Ink(card, tick - 2, cy - 10, tick + 2, cy + 10), tag + ": card row " + rows6[i].label + "'s tick");
        Check(!Ink(card, 0, cy + 60, int(card.width), cy + 68), tag + ": nothing between card rows " + std::to_string(i));
        if (rows6[i].keys.empty()) Check(Ink(card, right - 200, cy - 20, right, cy + 20, true), tag + ": card UNBOUND red");
      }
      if (!out.empty()) WritePng(out / ("card-" + tag + ".png"), card);
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  TestDefaults();
  TestRebound();
  TestControllerLayouts();
  TestLabels();
  TestWords();
  TestGeneration();
  TestBindingPictures();
  if (argc > 1) {
    std::filesystem::path out;
    if (argc > 2) {
      out = argv[2];
      std::filesystem::create_directories(out);
    }
    TestArt(argv[1], out);
    // With FM4's fonts' folder (the game's Fonts.zip's files) and the repository: the race keys' pictures drawn.
    if (argc > 4) TestBindingArt(argv[1], argv[3], argv[4], out);
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
