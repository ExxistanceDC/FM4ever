#include "exec/frontbuffer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/xenos.h>

namespace renderer::exec {

namespace xenos = rex::graphics::xenos;

namespace {

uint32_t Swap32(uint32_t v, xenos::Endian endian) {
  switch (endian) {
    case xenos::Endian::k8in16:
      return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
    case xenos::Endian::k8in32:
      return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    case xenos::Endian::k16in32:
      return (v >> 16) | (v << 16);
    default:
      return v;
  }
}

}  // namespace

bool DecodeFrontbuffer(const uint32_t fetch_dwords[6], const uint8_t* bytes, size_t size,
                       uint32_t* width_out, uint32_t* height_out, std::vector<uint16_t>* rgb10) {
  xenos::xe_gpu_texture_fetch_t fetch;
  std::memcpy(&fetch, fetch_dwords, sizeof(fetch));
  const uint32_t width = fetch.size_2d.width + 1, height = fetch.size_2d.height + 1;
  const bool is_8888 = fetch.format == xenos::TextureFormat::k_8_8_8_8 ||
                       fetch.format == xenos::TextureFormat::k_8_8_8_8_AS_16_16_16_16;
  const bool is_2101010 = fetch.format == xenos::TextureFormat::k_2_10_10_10 ||
                          fetch.format == xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16;
  if ((!is_8888 && !is_2101010) || !bytes) return false;
  const uint32_t pitch_texels = fetch.pitch << 5;
  rgb10->assign(size_t(width) * height * 3, 0);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const size_t offset =
          fetch.tiled ? size_t(rex::graphics::texture_util::GetTiledOffset2D(
                            int32_t(x), int32_t(y), pitch_texels, 2))
                      : (size_t(y) * pitch_texels + x) * 4;
      if (offset + 4 > size) continue;
      uint32_t v;
      std::memcpy(&v, bytes + offset, 4);
      v = Swap32(v, fetch.endianness);
      // Components as stored (x = lowest bits), then the fetch swizzle picks R, G, B.
      uint32_t c[6];
      if (is_8888) {
        for (int i = 0; i < 4; ++i) c[i] = ((v >> (8 * i)) & 0xFF) * 1023 / 255;
      } else {
        c[0] = (v >> 0) & 0x3FF;
        c[1] = (v >> 10) & 0x3FF;
        c[2] = (v >> 20) & 0x3FF;
        c[3] = ((v >> 30) & 0x3) * 341;
      }
      c[4] = 0;
      c[5] = 1023;
      uint16_t* out = &(*rgb10)[(size_t(y) * width + x) * 3];
      for (int i = 0; i < 3; ++i) {
        out[i] = uint16_t(c[std::min<uint32_t>(5, (uint32_t(fetch.swizzle) >> (3 * i)) & 7)]);
      }
    }
  }
  *width_out = width;
  *height_out = height;
  return true;
}

ImageDifference CompareRgb10(const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {
  ImageDifference result;
  const size_t n = std::min(a.size(), b.size()) / 3 * 3;
  if (!n) return result;
  double squared = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t pixel_error = 0;
    for (int c = 0; c < 3; ++c) {
      const int32_t d = int32_t(a[i + c]) - int32_t(b[i + c]);
      squared += double(d) * d;
      pixel_error = std::max<uint32_t>(pixel_error, uint32_t(std::abs(d)));
    }
    result.max_error = std::max(result.max_error, pixel_error);
    if (pixel_error > 4) ++result.differing;
  }
  const double mse = squared / double(n);
  result.psnr = mse > 0 ? 10.0 * std::log10(1023.0 * 1023.0 / mse) : 99.0;
  return result;
}

bool WriteBmp(const std::filesystem::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgb) {
  const uint32_t row = (width * 3 + 3) & ~3u;
  const uint32_t image = row * height;
  uint8_t header[54] = {'B', 'M'};
  auto put32 = [&header](size_t at, uint32_t v) { std::memcpy(header + at, &v, 4); };
  put32(2, 54 + image);
  put32(10, 54);
  put32(14, 40);
  put32(18, width);
  put32(22, height);
  header[26] = 1;
  header[28] = 24;
  put32(34, image);
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(header), sizeof(header));
  std::vector<uint8_t> line(row, 0);
  for (uint32_t y = height; y-- > 0;) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t* px = &rgb[(size_t(y) * width + x) * 3];
      line[x * 3 + 0] = px[2];  // BMP is BGR
      line[x * 3 + 1] = px[1];
      line[x * 3 + 2] = px[0];
    }
    out.write(reinterpret_cast<const char*>(line.data()), row);
  }
  return bool(out);
}

std::vector<uint8_t> To8Bit(const std::vector<uint16_t>& rgb10) {
  std::vector<uint8_t> rgb(rgb10.size());
  for (size_t i = 0; i < rgb10.size(); ++i) rgb[i] = uint8_t(rgb10[i] >> 2);
  return rgb;
}

}  // namespace renderer::exec
