// Frontbuffer decoding and image comparison, shared by fpk and the in-game shadow renderer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace renderer::exec {

// The image a swap presents: texture fetch constant 0 (6 dwords) over the bytes of its base level
// (starting at the texture's base address), untiled and decoded to 10-bit R, G, B per pixel (8-bit
// formats scaled up), with the fetch swizzle applied. False for formats not handled yet.
bool DecodeFrontbuffer(const uint32_t fetch_dwords[6], const uint8_t* bytes, size_t size,
                       uint32_t* width_out, uint32_t* height_out, std::vector<uint16_t>* rgb10);

struct ImageDifference {
  double psnr = 0;           // over 10-bit components, 99 when equal
  uint32_t max_error = 0;    // /1023
  size_t differing = 0;      // pixels off by more than 4/1023
};
ImageDifference CompareRgb10(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b);

// A 24-bit BMP from top-down 8-bit R, G, B rows; and 10-bit to 8-bit.
bool WriteBmp(const std::filesystem::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgb);
std::vector<uint8_t> To8Bit(const std::vector<uint16_t>& rgb10);

}  // namespace renderer::exec
