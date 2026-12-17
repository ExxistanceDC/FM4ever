// Controller button pictures for the host's own UI (the text entry and message boxes; the
// QUIT GAME? pop-up and the title's quit row; the benchmark page; ACHIEVEMENTS): the one place
// that draws them, in the style of the controller in use (app\pad_style.h), with the same
// pictures as the game's prompts in that style: Xbox, the game's own (read from the player's
// Textures.zip; its LB made of its RB and LT); PlayStation and Nintendo, the prompt icons in the art
// folder that the renderer draws in the game's place. A button whose
// picture is missing is drawn as a plain shape.
#pragma once

#include <cstdint>

#include <imgui.h>

namespace fm4::pad_glyphs {

enum class Button { kA, kB, kX, kY, kLB, kRB, kLT, kRT, kStart, kLeftStick, kBack };

// The picture's width at a given height.
float Width(Button button, float height);

// Draws the picture with its left edge at left_centre.x, centred on left_centre.y: `height` is a face
// button's size, the others in proportion as the game's pictures are; `font` writes the letters of a
// drawn shape (null: ImGui's current font).
void Draw(ImDrawList* draw, ImFont* font, ImVec2 left_centre, float height, Button button);

// The picture of a logical button in the style in use (Draw's), for pages that make their own
// textures (the QUIT GAME? popup, ACHIEVEMENTS): Xbox, the game's own pictures (UI4/..._F3 in
// Textures.zip); PlayStation and Nintendo, the prompt icons in the art folder (prompts\<style>\, the
// ones the renderer draws in the game's place). `ball` is where the round button sits in the picture,
// as fractions of its size (left/top and size), so a caller can size a picture of another shape
// alike. Null when there is none (the caller draws Draw()'s picture instead). A picture, once read,
// stays valid for the session; the style in use may change at any time (pad_style::Generation()
// tells a caller holding textures made from one to make them again).
struct Picture {
  uint32_t width = 0, height = 0;
  const uint8_t* rgba = nullptr;  // 8-bit R, G, B, A rows
  float ball_from = 0.0f, ball_size = 1.0f;
};
const Picture* PictureOf(Button button);
// The Xbox picture whatever the style in use (the game's own, as PictureOf in the Xbox style): the KEY BINDINGS
// screen names the pad's controls by them. Null without the player's Textures.zip.
const Picture* XboxPictureOf(Button button);

// The button's name in a prompt's words ("Press B to quit."), in the style in use: "A", "B", ... on
// an Xbox pad, "Cross", "Circle", ... on a PlayStation pad, Nintendo's letters on a Nintendo pad, the menu keys
// ("Enter", "Esc", ...) with the keyboard (its pictures from prompts\keyboard\, A as the wide ENTER key).
const char* NameOf(Button button);

}  // namespace fm4::pad_glyphs
