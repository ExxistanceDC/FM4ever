#include "app/pad_style.h"

#include <atomic>
#include <chrono>
#include <string>

#include <rex/cvar.h>
#include <rex/input/device.h>
#include <rex/input/input_system.h>

#include "app/host_input.h"
#include "app/key_prompt_art.h"
#include "app/keyboard_input.h"
#include "exec/wide_art.h"  // the native renderer's pad style source

REXCVAR_DEFINE_STRING(fm4_button_prompts, "auto", "FM4",
                      "Controller > BUTTON PROMPTS: the button prompts and controller "
                      "pictures - auto (the controller or keyboard in use), xbox, playstation, "
                      "nintendo or keyboard")
    .allowed({"auto", "xbox", "playstation", "nintendo", "keyboard"});
REXCVAR_DEFINE_BOOL(fm4_swap_ab, false, "FM4",
                    "Controller > SWAP A / B: with the Nintendo style, the right-hand face "
                    "button confirms and the bottom one goes back, as on a Switch");

namespace fm4::pad_style {
namespace {

using Clock = std::chrono::steady_clock;

// When the controller in use was last looked at (steady clock, ns; 0 = never - the clock counts from
// the PC's start, so the first look is due at once).
std::atomic<int64_t> g_checked{0};
std::atomic<uint8_t> g_in_use{uint8_t(Style::kXbox)};
std::atomic<uint32_t> g_generation{0};
std::atomic<uint32_t> g_last_key{UINT32_MAX};  // style | swapped << 8, as last seen
// The two settings, kept from their cvars by change callbacks (Install): the renderer's thread reads
// them, and a string cvar must not be read while the UI thread sets it.
std::atomic<uint8_t> g_choice{uint8_t(Choice::kAuto)};
std::atomic<bool> g_swap{false};

Choice ChoiceOf(std::string_view value) {
  if (value == "xbox") return Choice::kXbox;
  if (value == "playstation") return Choice::kPlayStation;
  if (value == "nintendo") return Choice::kNintendo;
  if (value == "keyboard") return Choice::kKeyboard;
  return Choice::kAuto;
}

Style StyleOf(rex::input::PadType type) {
  switch (type) {
    case rex::input::PadType::kPS3:
    case rex::input::PadType::kPS4:
    case rex::input::PadType::kPS5:
      return Style::kPlayStation;
    case rex::input::PadType::kSwitchPro:
    case rex::input::PadType::kSwitchJoyConLeft:
    case rex::input::PadType::kSwitchJoyConRight:
    case rex::input::PadType::kSwitchJoyConPair:
      return Style::kNintendo;
    default:
      return Style::kXbox;
  }
}

// Notes a change of what the prompts show, for Generation().
void Note(Style style, bool swapped) {
  const uint32_t key = uint32_t(style) | (swapped ? 0x100u : 0u);  // (the keyboard's sets: one style)
  if (g_last_key.exchange(key) != key) g_generation.fetch_add(1);
}

uint32_t RendererStyle() { return RendererIndex(); }

// The SDK's keyboard and mouse device (rex::input::mnk, "Keyboard and Mouse"; "Keyboard" in its passthrough
// mode, which FM4ever does not use).
bool IsKeyboard(const rex::input::DeviceInfo& device) {
  return device.synthetic && device.name == "Keyboard and Mouse";
}

}  // namespace

Style OfControllerInUse() {
  const int64_t now = Clock::now().time_since_epoch().count();
  int64_t checked = g_checked.load(std::memory_order_relaxed);
  // At most every 50 ms, by one caller at a time: the query takes the input system's lock.
  if (now - checked >= 50'000'000 &&
      g_checked.compare_exchange_strong(checked, now, std::memory_order_relaxed)) {
    // A real pad or the keyboard changes it: the port's own synthetic pads (the benchmark's,
    // which drives the game through a run and is then the device last used until the player presses
    // something, and the scripted test pad) leave the style of the device last in hand; so does no device.
    // Before anything is pressed the first device of the player is in use: the first pad, or the keyboard
    // when there is none.
    rex::input::DeviceInfo device;
    if (host_input::ActiveDevice(&device)) {
      if (IsKeyboard(device)) {
        g_in_use.store(uint8_t(Style::kKeyboard), std::memory_order_relaxed);
      } else if (!device.synthetic) {
        g_in_use.store(uint8_t(StyleOf(device.pad_type)), std::memory_order_relaxed);
      }
    }
  }
  return Style(g_in_use.load(std::memory_order_relaxed));
}

Choice Chosen() { return Choice(g_choice.load(std::memory_order_relaxed)); }

Style Current() {
  Style style;
  switch (Chosen()) {
    case Choice::kXbox: style = Style::kXbox; break;
    case Choice::kPlayStation: style = Style::kPlayStation; break;
    case Choice::kNintendo: style = Style::kNintendo; break;
    case Choice::kKeyboard: style = Style::kKeyboard; break;
    default: style = OfControllerInUse(); break;
  }
  Note(style, style == Style::kNintendo && g_swap.load(std::memory_order_relaxed));
  return style;
}

bool FaceButtonsSwapped() {
  return Current() == Style::kNintendo && g_swap.load(std::memory_order_relaxed);
}

uint32_t StyleIndex() {
  const Style style = Current();
  if (style == Style::kKeyboard) return 0;
  return style == Style::kNintendo && g_swap.load(std::memory_order_relaxed) ? 3u : uint32_t(style);
}

uint32_t RendererIndex() {
  if (Current() == Style::kKeyboard) return kKeyboardIndex + uint32_t(keyboard_input::PromptSet());
  return StyleIndex();
}

uint32_t Generation() {
  // The keyboard's pictures and words also change with its keys.
  const Style style = Current();
  const uint32_t keys = style == Style::kKeyboard ? uint32_t(key_prompt_art::Generation()) : 0u;
  return g_generation.load() + keys;
}

void Install(rex::input::InputSystem* input) {
  static std::atomic<bool> installed{false};
  if (!input || installed.exchange(true)) return;
  g_choice = uint8_t(ChoiceOf(REXCVAR_GET(fm4_button_prompts)));
  g_swap = REXCVAR_GET(fm4_swap_ab);
  rex::cvar::RegisterChangeCallback("fm4_button_prompts", [](std::string_view, std::string_view v) {
    g_choice = uint8_t(ChoiceOf(v));
  });
  rex::cvar::RegisterChangeCallback("fm4_swap_ab", [](std::string_view, std::string_view v) {
    g_swap = v == "true" || v == "1";
  });
  renderer::exec::SetPadStyleSource(&RendererStyle);
  // SWAP A / B: per device, as the prompts show it - a Nintendo-style pad under AUTO, every pad under
  // NINTENDO. Asked inside the input system's lock on every read: atomics only.
  input->SetFaceButtonSwap([](const rex::input::DeviceInfo& device) {
    if (!g_swap.load(std::memory_order_relaxed)) return false;
    const Choice choice = Chosen();
    return choice == Choice::kNintendo ||
           (choice == Choice::kAuto && StyleOf(device.pad_type) == Style::kNintendo);
  });
}

}  // namespace fm4::pad_style
