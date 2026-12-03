// The scene held while the game changes the room around a menu's car (the paint room's
// room list; exec\scene_hold.cpp, shaders\scene_hold.hlsl).
//
// The game unloads a room before it loads the next, so for a moment the car stands in grey with
// flat light, then in the new room half loaded (its walls missing, the car black with magenta
// reflections) before the room settles. Instead, the scene's last frame before the change is held:
// at the frame's tone-map draw (the 3D scene's final composite, before any 2D draw goes over it) a
// copy of the composite is taken, and every frame after it gets that picture drawn over its
// composite - the HUD, menus and pop-ups are drawn after it, so they stay live. Once the caller
// lets go, the picture fades out over the new room (a crossfade). While holding, the live scene
// under the picture can be measured (its mean colour in 4 x 4 cells), so the caller can tell when
// the new room has stopped changing.
#pragma once

#include <cstdint>

namespace renderer::exec {

// Asked once per frame, at its first tone-map draw (Executor::set_scene_hold_source).
struct SceneHoldRequest {
  // Cover the scene with the held picture. When nothing is held yet (or the last picture is fading
  // out), this frame's scene - with the fading picture over it - becomes the held picture, and the
  // frames after it show it.
  bool hold = false;
  // While holding: measure the live scene under the picture (reported a few frames later).
  bool measure = false;
  // Once `hold` is let go: how long the held picture takes to fade out.
  float fade_seconds = 0.35f;
  // A hold may come soon (the screens that offer it are up): its textures are made now, at the
  // frame's size, so the first picture costs no more than the others.
  bool prepare = false;
};

// Told after the frame's decision (once per frame), and for every measurement read back.
struct SceneHoldReport {
  uint32_t pictures = 0;  // pictures taken so far (one more: the one asked for is held)
  bool holding = false;   // the held picture covers the scene
  float weight = 0.0f;    // its share in this frame (fading: below 1)
  // A measurement of a live frame under the picture: the mean colour (0-1, the composite's encoding)
  // of 4 x 4 cells, row by row, R, G, B each.
  bool measured = false;
  float cells[48] = {};
};

}  // namespace renderer::exec
