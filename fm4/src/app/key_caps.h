// The keyboard's key caps: the pictures of the prompts that
// follow the key bindings, and of the KEY BINDINGS screen's keys.
// Style A, (a dark face, a light rim, Inter SemiBold letters).
//
// Two sources, one look:
//   - the cap library, an atlas FM4ever ships (art\prompts\keycaps\keycaps.png and its index keycaps.txt;
//     made by --library): every key's square cap as the US layout prints it, the long keys' wide keys, the
//     mouse buttons, and the pictures the prompt sets drew (clusters such as W / A S D, the HUD's D-pads,
//     the tab labels) pixel for pixel - so the prompts on the default keys are exactly the old pictures;
//   - drawn here at run time in Inter (embedded in FM4ever, renderer exec\overlay_font.h) the same way the script
//     draws, for what the atlas cannot hold: another keyboard layout's letters, a new pair or cluster of keys, a tab
//     label with another key, a HUD D-pad of another key.
// Pure CPU code, both platforms; no SDK or game state.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "app/game_ui_art.h"
#include "app/key_prompts.h"

namespace fm4::key_caps {

using Image = game_ui_art::Image;  // 8-bit R, G, B, A rows, natural colours

class Library {
 public:
  // The atlas and its index ("name x y w h" a line, '#' comments). False when nothing usable was read.
  bool Load(const Image& atlas, std::string_view index);
  const Image* Find(std::string_view name) const;
  size_t size() const { return pictures_.size(); }

 private:
  std::map<std::string, Image, std::less<>> pictures_;
};

// A prompt picture. `from_library` (optional): whether the atlas had it whole.
Image Draw(const Library& library, const key_prompts::Recipe& recipe, const key_prompts::CharLabels& labels,
           bool* from_library = nullptr);

// A key's cap for FM4ever's own pages (the KEY BINDINGS screen): a long key's wide key when `wide`, else the square
// cap (128x128, the cap over 16-112).
Image KeyCap(const Library& library, uint8_t key, bool wide, const key_prompts::CharLabels& labels);

// The cap's face within its picture: the square caps' 16-112 of 128; a wide key's 16 px rim of its 128 height.
constexpr float kSquareFaceFrom = 16.0f / 128.0f, kSquareFaceSize = 96.0f / 128.0f;

// A picture brought to another size (Lanczos, as the HUD D-pads' fits; 's lists and card).
Image Resized(const Image& image, uint32_t width, uint32_t height);

}  // namespace fm4::key_caps
