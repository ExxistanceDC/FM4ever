// FM4ever's own pages drawn over the game (My Profile's ACHIEVEMENTS, the pop-ups of app\popup_look.h) drawn again
// on the CPU into a screenshot (F12, gpu\screenshot.h): the page as ImGui drew it - its triangles, their colours and
// pictures - and its texts in FM4's font, drawn again from the font at the screenshot's size.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include "app/game_font.h"
#include "app/game_ui_art.h"

namespace fm4::shot_raster {

using game_ui_art::Image;

struct Capture {
  float display_w = 0.0f, display_h = 0.0f;
  std::vector<ImDrawVert> vertices;  // display pixels
  struct Triangle {
    uint32_t a, b, c;
    int picture;  // into pictures; -1: plain colour (ImGui's white texel)
    uint32_t order = 0;  // its place in the draw list (index position): texts drawn in between keep their place
  };
  std::vector<Triangle> triangles;
  std::vector<std::shared_ptr<const Image>> pictures;
  // The texts in FM4's font, drawn again from the font at the screenshot's size (their picture's
  // triangles are then left out): display pixels, the colour with the page's fade.
  struct VectorText {
    const game_font::Font* font;
    std::u16string text;
    float cap, ring, ring_width;  // display pixels
    float x, baseline;            // the origin (a ring: its centre)
    ImU32 colour;
    // Drawn only between these display x (a text scrolling in its box, the in-game guide's); by
    // default nowhere cut.
    float clip_x0 = -1.0e9f, clip_x1 = 1.0e9f;
    // Its place among the triangles (theirs `order`): drawn before the first triangle placed after it, so a shape
    // drawn over a text (a pop-up over a list, the KEY BINDINGS screen's) covers it as on screen. By
    // default after every triangle.
    uint32_t order = UINT32_MAX;
  };
  std::vector<VectorText> texts;
  int text_picture = -1;  // the texts' picture, in `pictures` (-1: none)
  int64_t taken = 0;      // steady_clock ticks
};

// The capture into a screenshot (8-bit R, G, B rows of the presented frame as it is shown, which is as large as
// the window holds and centred in it): its display coordinates mapped onto the image, each triangle filled with its
// colours and picture and blended over (an edge shared by two triangles belongs to one of them), then the texts.
void Rasterize(const Capture& cap, uint32_t width, uint32_t height, std::vector<uint8_t>* rgb);

}  // namespace fm4::shot_raster
