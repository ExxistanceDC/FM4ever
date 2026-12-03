// The controller style the button prompts and controller pictures follow: the game's own
// prompt icons and its four pad pictures (swapped by the renderer, gpu\wide_art.cpp), and every
// prompt the port draws itself (app\pad_glyphs.h).
//
// CONTROLLER > BUTTON PROMPTS (fm4_button_prompts) picks it: AUTO follows the controller in use (the
// device that last produced real input, as the SDK's active-device tracker keeps it per guest user,
// of the guest user that last pressed a button), or one style always. Styles, not devices: every
// pad maps to one of three - PlayStation pads (PS3 / PS4 / PS5) to PlayStation, the Switch Pro
// Controller and Joy-Cons to Nintendo, everything else (Xbox pads, the Steam Deck and Steam
// Controller, unknown and synthetic devices) to Xbox.
//
// SWAP A / B (fm4_swap_ab, Nintendo style only): the right-hand face button (Nintendo's A) confirms
// and the bottom one (Nintendo's B) goes back, as on a Switch; the swap is made in the SDK's input
// layer, before the game or the port's own pages read the pad.
#pragma once

#include <cstdint>

namespace rex::input {
class InputSystem;
}

namespace fm4::pad_style {

// The pads' order is the renderer's style index (WideArtImage::style) and must not
// change. The keyboard is a style of its own with four sets of keys (RendererIndex).
enum class Style : uint8_t { kXbox = 0, kPlayStation = 1, kNintendo = 2, kKeyboard = 3 };
constexpr int kStyleCount = 4;

// BUTTON PROMPTS' choices, in the row's order.
enum class Choice : uint8_t { kAuto = 0, kXbox = 1, kPlayStation = 2, kNintendo = 3, kKeyboard = 4 };

// The style in use now (any thread; the controller in use is looked at at most every 50 ms).
Style Current();
// The style of the controller in use, whatever BUTTON PROMPTS says (Xbox when none answers).
Style OfControllerInUse();
// BUTTON PROMPTS as set (fm4_button_prompts).
Choice Chosen();
// SWAP A / B is on and the style in use is Nintendo: the confirm button is the right-hand one.
bool FaceButtonsSwapped();
// The pad style in use as an index (the controller pictures, their lines and the pads' words follow it): the
// Style, 3 for Nintendo with SWAP A / B on (its confirm and back prompts change places); the keyboard takes the
// Xbox pictures, 0.
uint32_t StyleIndex();
// The renderer's style index (gpu\wide_art.cpp's style folders): StyleIndex for a pad; for the keyboard 4 + the
// set of keys on the screen now (app\keyboard_input.h PromptSet: 4 the menus, 5 / 6 a race in the numpad /
// no-numpad layout, 7 a free camera), so a prompt shows the key that does it there. Any thread.
constexpr uint32_t kKeyboardIndex = 4;
uint32_t RendererIndex();
// Changes with every change of Current() or FaceButtonsSwapped(), so a host page that caches
// pictures or words can tell it must rebuild them (any thread).
uint32_t Generation();

// The renderer's style source and the SDK's swap hook installed (once, when the input system
// exists: app\host_input.cpp's SetInputSystem calls it).
void Install(rex::input::InputSystem* input);

}  // namespace fm4::pad_style
