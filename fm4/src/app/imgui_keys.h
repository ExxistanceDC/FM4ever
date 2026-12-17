// Keys by virtual-key number (app\keyboard_pad.h key::, the binding table's numbers) as FM4ever's own pages see them
// through ImGui. The SDK's ImGui drawer gets the window's key events and turns each virtual key
// into an ImGuiKey by its own table (rex/ui/imgui_drawer.cpp VirtualKeyToImGuiKey); this is the same table, so a
// bound key reads on a page as what the drawer made of it. Numpad Enter reaches the drawer as Enter (one virtual key,
// sdl_virtual_key.cpp), the mouse's left and right buttons as ImGui's mouse buttons 0 and 1, its side buttons as 3
// and 4 (SDK patch 0192), the wheel keys as ImGui's wheel; the middle button and the keys the drawer has no entry for
// read as never pressed.
#pragma once

#include <cstdint>

#include <imgui.h>

namespace fm4::imgui_keys {

// The ImGuiKey the SDK's drawer gives a virtual key (ImGuiKey_None: none).
constexpr ImGuiKey KeyOf(uint8_t vk) {
  if (vk >= 'A' && vk <= 'Z') return ImGuiKey(ImGuiKey_A + (vk - 'A'));
  if (vk >= '0' && vk <= '9') return ImGuiKey(ImGuiKey_0 + (vk - '0'));
  if (vk >= 0x60 && vk <= 0x69) return ImGuiKey(ImGuiKey_Keypad0 + (vk - 0x60));
  if (vk >= 0x70 && vk <= 0x7B) return ImGuiKey(ImGuiKey_F1 + (vk - 0x70));  // F1-F12 (the drawer has no F13+)
  switch (vk) {
    case 0x09: return ImGuiKey_Tab;
    case 0x25: return ImGuiKey_LeftArrow;
    case 0x27: return ImGuiKey_RightArrow;
    case 0x26: return ImGuiKey_UpArrow;
    case 0x28: return ImGuiKey_DownArrow;
    case 0x24: return ImGuiKey_Home;
    case 0x23: return ImGuiKey_End;
    case 0x21: return ImGuiKey_PageUp;
    case 0x22: return ImGuiKey_PageDown;
    case 0x2D: return ImGuiKey_Insert;
    case 0x2E: return ImGuiKey_Delete;
    case 0x08: return ImGuiKey_Backspace;
    case 0x0D: return ImGuiKey_Enter;
    case 0x1B: return ImGuiKey_Escape;
    case 0x20: return ImGuiKey_Space;
    case 0x10: return ImGuiKey_LeftShift;  // both Shifts are one key to the driver
    case 0x11: return ImGuiKey_LeftCtrl;   // both Ctrls too
    case 0x12: return ImGuiKey_LeftAlt;
    case 0x14: return ImGuiKey_CapsLock;
    case 0x90: return ImGuiKey_NumLock;
    case 0x91: return ImGuiKey_ScrollLock;
    case 0x2C: return ImGuiKey_PrintScreen;
    case 0x13: return ImGuiKey_Pause;
    case 0xC0: return ImGuiKey_GraveAccent;
    case 0xBD: return ImGuiKey_Minus;
    case 0xBB: return ImGuiKey_Equal;
    case 0xDB: return ImGuiKey_LeftBracket;
    case 0xDD: return ImGuiKey_RightBracket;
    case 0xDC: return ImGuiKey_Backslash;
    case 0xBA: return ImGuiKey_Semicolon;
    case 0xDE: return ImGuiKey_Apostrophe;
    case 0xBC: return ImGuiKey_Comma;
    case 0xBE: return ImGuiKey_Period;
    case 0xBF: return ImGuiKey_Slash;
    case 0x6B: return ImGuiKey_KeypadAdd;
    case 0x6D: return ImGuiKey_KeypadSubtract;
    case 0x6A: return ImGuiKey_KeypadMultiply;
    case 0x6F: return ImGuiKey_KeypadDivide;
    case 0x6E: return ImGuiKey_KeypadDecimal;
    default: return ImGuiKey_None;
  }
}

// The ImGui mouse button of a mouse "key" (0x01 left, 0x02 right; the side buttons 0x05 / 0x06 as ImGui's 3 / 4,
// SDK patch 0192), -1 for any other.
constexpr int MouseOf(uint8_t vk) {
  switch (vk) {
    case 0x01: return 0;
    case 0x02: return 1;
    case 0x05: return 3;
    case 0x06: return 4;
    default: return -1;
  }
}

// The wheel "keys" (0x0A up, 0x0B down): the way ImGui's wheel turns, +1 / -1; 0 for any other.
constexpr int WheelOf(uint8_t vk) { return vk == 0x0A ? 1 : (vk == 0x0B ? -1 : 0); }

// The key went down this frame (with `repeat`, also its auto-repeats while held; a wheel key: a notch this frame).
// Inside an ImGui frame.
inline bool Pressed(uint8_t vk, bool repeat) {
  if (const int way = WheelOf(vk)) return ImGui::GetIO().MouseWheel * float(way) > 0.0f;
  if (const int button = MouseOf(vk); button >= 0) return ImGui::IsMouseClicked(button, repeat);
  const ImGuiKey key = KeyOf(vk);
  return key != ImGuiKey_None && ImGui::IsKeyPressed(key, repeat);
}

}  // namespace fm4::imgui_keys
