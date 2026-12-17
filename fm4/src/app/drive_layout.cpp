// The keyboard's race keys under the CONTROLLER page's layout (see drive_layout.h).
#include "app/drive_layout.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fm4::keyboard_pad {
namespace {

// The pad buttons of the button slots (Slot::kDpadUp .. Slot::kY), in the enum's order.
constexpr uint16_t kSlotButtons[] = {kDpadUp,     kDpadDown,     kDpadLeft,      kDpadRight, kStart,
                                     kBack,       kLeftThumb,    kRightThumb,    kLeftShoulder,
                                     kRightShoulder, kA,         kB,             kX,         kY};
static_assert(std::size(kSlotButtons) == size_t(Slot::kY) - size_t(Slot::kDpadUp) + 1);

bool IsButton(Slot s) { return s >= Slot::kDpadUp && s <= Slot::kY; }
bool IsTrigger(Slot s) { return s == Slot::kLeftTrigger || s == Slot::kRightTrigger; }
uint16_t ButtonOf(Slot s) { return IsButton(s) ? kSlotButtons[size_t(s) - size_t(Slot::kDpadUp)] : 0; }

// A stick half's axis (0 left X, 1 left Y, 2 right X, 3 right Y) and its sign.
struct Half {
  int axis;
  int sign;
};
bool HalfOf(Slot s, Half* out) {
  switch (s) {
    case Slot::kLeftUp: *out = {1, 1}; return true;
    case Slot::kLeftDown: *out = {1, -1}; return true;
    case Slot::kLeftLeft: *out = {0, -1}; return true;
    case Slot::kLeftRight: *out = {0, 1}; return true;
    case Slot::kRightUp: *out = {3, 1}; return true;
    case Slot::kRightDown: *out = {3, -1}; return true;
    case Slot::kRightLeft: *out = {2, -1}; return true;
    case Slot::kRightRight: *out = {2, 1}; return true;
    default: return false;
  }
}

// The RACE actions' game actions, by id (key_bindings.cpp kRaceActions).
struct RaceDrive {
  const char* id;
  uint8_t action;
};
constexpr RaceDrive kRaceDrive[] = {
    {"accelerate", drive::kGas},           {"brake", drive::kBrake},
    {"steer_left", drive::kSteer},         {"steer_right", drive::kSteer},
    {"handbrake", drive::kHandbrake},      {"shift_up", drive::kShiftUp},
    {"shift_down", drive::kShiftDown},     {"clutch", drive::kClutch},
    {"camera", drive::kCamera},            {"look_forward", drive::kLookForward},
    {"look_back", drive::kLookBack},       {"look_left", drive::kLookLeft},
    {"look_right", drive::kLookRight},     {"look_straight_back", drive::kLookStraightBack},
    {"rewind", drive::kRewind},            {"pause", drive::kNone},
    {"telemetry_up", drive::kTelemetry},   {"telemetry_down", drive::kTelemetry},
    {"heat", drive::kHeatDamage},
};

// The slots a game control covers (a whole axis both halves), for "the layout leaves this control free".
void CoveredSlots(uint8_t c, std::vector<Slot>* out) {
  switch (c) {
    case control::kLeftX: out->insert(out->end(), {Slot::kLeftLeft, Slot::kLeftRight}); return;
    case control::kLeftY: out->insert(out->end(), {Slot::kLeftUp, Slot::kLeftDown}); return;
    case control::kRightX: out->insert(out->end(), {Slot::kRightLeft, Slot::kRightRight}); return;
    case control::kRightY: out->insert(out->end(), {Slot::kRightUp, Slot::kRightDown}); return;
    case control::kDpadX: out->insert(out->end(), {Slot::kDpadLeft, Slot::kDpadRight}); return;
    case control::kDpadY: out->insert(out->end(), {Slot::kDpadUp, Slot::kDpadDown}); return;
    default: {
      const Slot s = SlotOfControl(c, 1);
      if (s != Slot::kNone) out->push_back(s);
    }
  }
}

}  // namespace

Slot SlotOf(const Effect& effect) {
  if (effect.buttons && effect.axis != Axis::kNone) return Slot::kNone;
  if (effect.buttons) {
    for (size_t i = 0; i < std::size(kSlotButtons); ++i) {
      if (effect.buttons == kSlotButtons[i]) return Slot(size_t(Slot::kDpadUp) + i);
    }
    return Slot::kNone;
  }
  const bool plus = effect.direction > 0;
  switch (effect.axis) {
    case Axis::kLeftTrigger: return Slot::kLeftTrigger;
    case Axis::kRightTrigger: return Slot::kRightTrigger;
    case Axis::kLeftX: return plus ? Slot::kLeftRight : Slot::kLeftLeft;
    case Axis::kLeftY: return plus ? Slot::kLeftUp : Slot::kLeftDown;
    case Axis::kRightX: return plus ? Slot::kRightRight : Slot::kRightLeft;
    case Axis::kRightY: return plus ? Slot::kRightUp : Slot::kRightDown;
    default: return Slot::kNone;
  }
}

Slot SlotOfControl(uint8_t c, int direction) {
  const bool plus = direction >= 0;
  switch (c) {
    case control::kDpadUp: return Slot::kDpadUp;
    case control::kDpadDown: return Slot::kDpadDown;
    case control::kDpadLeft: return Slot::kDpadLeft;
    case control::kDpadRight: return Slot::kDpadRight;
    case control::kStart: return Slot::kStart;
    case control::kBack: return Slot::kBack;
    case control::kLeftThumb: return Slot::kLeftThumb;
    case control::kRightThumb: return Slot::kRightThumb;
    case control::kLb: return Slot::kLeftShoulder;
    case control::kRb: return Slot::kRightShoulder;
    case control::kLt: return Slot::kLeftTrigger;
    case control::kRt: return Slot::kRightTrigger;
    case control::kA: return Slot::kA;
    case control::kB: return Slot::kB;
    case control::kX: return Slot::kX;
    case control::kY: return Slot::kY;
    case control::kLeftUp: return Slot::kLeftUp;
    case control::kLeftDown: return Slot::kLeftDown;
    case control::kLeftLeft: return Slot::kLeftLeft;
    case control::kLeftRight: return Slot::kLeftRight;
    case control::kRightUp: return Slot::kRightUp;
    case control::kRightDown: return Slot::kRightDown;
    case control::kRightLeft: return Slot::kRightLeft;
    case control::kRightRight: return Slot::kRightRight;
    case control::kLeftX: return plus ? Slot::kLeftRight : Slot::kLeftLeft;
    case control::kLeftY: return plus ? Slot::kLeftUp : Slot::kLeftDown;
    case control::kRightX: return plus ? Slot::kRightRight : Slot::kRightLeft;
    case control::kRightY: return plus ? Slot::kRightUp : Slot::kRightDown;
    case control::kDpadX: return plus ? Slot::kDpadRight : Slot::kDpadLeft;
    // The D-pad's Y: up is -1 (sub_822B3FF0's table at 0x82D8BB00); no layout binds it to driving.
    case control::kDpadY: return plus ? Slot::kDpadDown : Slot::kDpadUp;
    default: return Slot::kNone;
  }
}

const char* SlotName(Slot slot) {
  static constexpr const char* kNames[] = {
      "nothing", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT", "START", "BACK", "LEFT STICK PRESS",
      "RIGHT STICK PRESS", "LB", "RB", "A", "B", "X", "Y", "LT", "RT", "LEFT STICK UP", "LEFT STICK DOWN",
      "LEFT STICK LEFT", "LEFT STICK RIGHT", "RIGHT STICK UP", "RIGHT STICK DOWN", "RIGHT STICK LEFT",
      "RIGHT STICK RIGHT"};
  static_assert(std::size(kNames) == kSlotCount);
  return size_t(slot) < kSlotCount ? kNames[size_t(slot)] : "?";
}

uint8_t DriveActionOf(size_t race_action) {
  const std::span<const Action> actions = Actions(Group::kRace);
  if (race_action >= actions.size()) return drive::kNone;
  for (const RaceDrive& d : kRaceDrive) {
    if (std::strcmp(d.id, actions[race_action].id) == 0) return d.action;
  }
  return drive::kNone;
}

RaceRemap::RaceRemap() {
  for (size_t s = 0; s < kSlotCount; ++s) to[s] = Slot(s);
}

RaceLayout BuildRaceLayout(std::span<const DriveBind> binds) {
  RaceLayout out;
  std::vector<Slot> taken;  // every slot a driving action has
  for (const DriveBind& b : binds) CoveredSlots(b.control, &taken);
  const std::span<const Action> actions = Actions(Group::kRace);
  out.target.resize(actions.size(), Slot::kNone);
  out.fate.resize(actions.size(), Fate::kNone);
  for (size_t i = 0; i < actions.size(); ++i) {
    const Slot own = SlotOf(actions[i].effect);
    const uint8_t action = DriveActionOf(i);
    Slot target = Slot::kNone;
    Fate fate = Fate::kNone;
    if (action == drive::kNone) {
      target = own;  // PAUSE: Start, not a driving action
      fate = Fate::kSame;
    } else {
      const int direction = actions[i].effect.direction < 0 ? -1 : 1;
      Slot first = Slot::kNone;
      bool has_own = false;
      for (const DriveBind& b : binds) {
        if (b.action != action) continue;
        const Slot s = SlotOfControl(b.control, direction);
        if (s == Slot::kNone) continue;
        if (first == Slot::kNone) first = s;
        if (s == own) has_own = true;
      }
      if (has_own) {
        target = own;
        fate = Fate::kSame;
      } else if (first != Slot::kNone) {
        target = first;
        fate = Fate::kMoved;
      } else if (std::find(taken.begin(), taken.end(), own) == taken.end()) {
        target = own;
        fate = Fate::kKept;
      }
    }
    out.target[i] = target;
    out.fate[i] = fate;
    if (own != Slot::kNone) {
      out.remap.to[size_t(own)] = target;
      if (target != own) out.remap.identity = false;
    }
  }
  return out;
}

std::string DescribeRaceLayout(const RaceLayout& layout) {
  const std::span<const Action> actions = Actions(Group::kRace);
  std::string moved, none;
  for (size_t i = 0; i < actions.size() && i < layout.fate.size(); ++i) {
    switch (layout.fate[i]) {
      case Fate::kMoved:
        moved += std::string(moved.empty() ? "" : ", ") + actions[i].label + ": " + SlotName(layout.target[i]);
        break;
      case Fate::kKept:
        none += std::string(none.empty() ? "" : "; ") + actions[i].label +
                ": no control in this layout, its keys keep " + SlotName(layout.target[i]) + " (free here)";
        break;
      case Fate::kNone:
        none += std::string(none.empty() ? "" : "; ") + actions[i].label +
                ": no control in this layout, its keys do nothing in a race";
        break;
      default:
        break;
    }
  }
  if (moved.empty() && none.empty()) return "as the default layout";
  if (moved.empty()) return none;
  if (none.empty()) return moved;
  return moved + "; " + none;
}

Pad RemapRacePad(const RaceRemap& remap, const Pad& pad, bool gas_held, bool brake_held) {
  // Each source slot: its value (0..1) and whether it counts as pressed.
  std::array<float, kSlotCount> value{};
  std::array<bool, kSlotCount> held{};
  for (size_t s = size_t(Slot::kDpadUp); s <= size_t(Slot::kY); ++s) {
    held[s] = (pad.buttons & ButtonOf(Slot(s))) != 0;
    value[s] = held[s] ? 1.0f : 0.0f;
  }
  value[size_t(Slot::kLeftTrigger)] = float(pad.left_trigger) / 255.0f;
  value[size_t(Slot::kRightTrigger)] = float(pad.right_trigger) / 255.0f;
  held[size_t(Slot::kLeftTrigger)] = brake_held;
  held[size_t(Slot::kRightTrigger)] = gas_held;
  const int16_t sticks[4] = {pad.lx, pad.ly, pad.rx, pad.ry};
  for (size_t s = size_t(Slot::kLeftUp); s <= size_t(Slot::kRightRight); ++s) {
    Half h;
    HalfOf(Slot(s), &h);
    const float v = float(sticks[h.axis]) / 32767.0f * float(h.sign);
    value[s] = std::max(0.0f, v);
    held[s] = value[s] > 0.0f;
  }

  Pad out;
  out.capture_mouse = pad.capture_mouse;
  float axes[4] = {};
  float triggers[2] = {};
  for (size_t s = 1; s < kSlotCount; ++s) {
    if (!held[s] && value[s] <= 0.0f) continue;
    const Slot to = remap.to[s];
    if (to == Slot::kNone) continue;
    Half h;
    if (IsButton(to)) {
      if (held[s]) out.buttons |= ButtonOf(to);
    } else if (IsTrigger(to)) {
      float& t = triggers[to == Slot::kRightTrigger ? 1 : 0];
      t = std::max(t, value[s]);
    } else if (HalfOf(to, &h)) {
      axes[h.axis] += float(h.sign) * value[s];
    }
  }
  auto stick = [](float v) { return int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); };
  auto trigger = [](float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
  out.lx = stick(axes[0]);
  out.ly = stick(axes[1]);
  out.rx = stick(axes[2]);
  out.ry = stick(axes[3]);
  out.left_trigger = trigger(triggers[0]);
  out.right_trigger = trigger(triggers[1]);
  return out;
}

}  // namespace fm4::keyboard_pad
