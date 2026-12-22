// FM4's own UI pictures for the recomp's host pages, read from the game's files at run time
// (media\UI\Textures.zip under game_data_root; nothing of the game is in the source): the
// benchmark's loading screen draws the game's loading screen with them.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace fm4::game_ui_art {

struct Image {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;  // 8-bit R, G, B, A rows
};

// A texture of Textures.zip by its member name ("UI4/Common/LOADING_SPINNER_RGB.xds"): the base
// level as RGBA. False (and a log line) when the file or member is missing, the member fails its
// CRC, or the texture is not a plain 2D 8_8_8_8 one.
bool LoadUiTexture(std::string_view member, Image* out);

// A car's picture as the car lists show it (768 x 288: the 3/4 view in the left 608 columns), the disc's or an
// installed package's. False when it has none. Any thread; the first call looks through every package (keep it off
// the UI and game threads).
bool LoadCarPicture(uint32_t car_id, Image* out);

// A member of one of the game's UI archives (media\UI\<zip_name>, e.g. "Fonts.zip"), decompressed and
// CRC-checked. False (and a log line) when it cannot be read.
bool ReadUiZipMember(std::string_view zip_name, std::string_view member, std::vector<uint8_t>* out);

}  // namespace fm4::game_ui_art
