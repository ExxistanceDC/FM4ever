#include "app/game_ui_art.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/logging.h>
#include <rex/system/lzx.h>

#include "app/install_paths.h"
#include "app/path_text.h"

namespace fm4::game_ui_art {
namespace {

namespace fs = std::filesystem;

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

uint32_t Crc32(const std::vector<uint8_t>& data) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t b : data) crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

// A member of a Forza zip (docs: scripts\data\fzip.py): stored, or method 21 - XMemCompress LZX
// without a stream header, as chunks `FF <u16 BE frame size> <u16 BE size>` (a frame shorter than
// 32 KB, the last) or `<u16 BE size>` (a 32 KB frame), each followed by its compressed bytes; the
// window is 128 KB. The chunks' bytes, joined, are the LZX stream the SDK's decoder reads.
// First the zip's directory: the file opened, its size and the central directory's bytes.
bool ReadDirectory(const fs::path& zip, std::ifstream& in, uint64_t* zip_size, std::vector<uint8_t>* directory,
                   std::string* why) {
  in.open(zip, std::ios::binary);
  if (!in) {
    *why = "cannot open the file";
    return false;
  }
  in.seekg(0, std::ios::end);
  const std::streamoff told = in.tellg();
  if (told < 0) {
    *why = "cannot read the file";
    return false;
  }
  const uint64_t size = uint64_t(told);
  const uint64_t tail = std::min<uint64_t>(size, 0x10000 + 22);
  std::vector<uint8_t> end(tail);
  in.seekg(std::streamoff(size - tail));
  in.read(reinterpret_cast<char*>(end.data()), std::streamsize(tail));
  if (tail < 22) return false;
  size_t eocd = tail - 22;
  while (Le32(&end[eocd]) != 0x06054B50) {
    if (eocd == 0) {
      *why = "no zip directory";
      return false;
    }
    --eocd;
  }
  const uint32_t cd_size = Le32(&end[eocd + 12]), cd_offset = Le32(&end[eocd + 16]);
  // Every size from the zip's own fields is held to the file's size before it is used: a damaged
  // or hand-made file can claim anything.
  if (uint64_t(cd_offset) + cd_size > size) {
    *why = "zip directory past the end of the file";
    return false;
  }
  directory->resize(cd_size);
  in.seekg(cd_offset);
  in.read(reinterpret_cast<char*>(directory->data()), cd_size);
  *zip_size = size;
  return bool(in);
}

bool ReadMember(const fs::path& zip, std::string_view member, std::vector<uint8_t>* out,
                std::string* why) {
  std::ifstream in;
  uint64_t size = 0;
  std::vector<uint8_t> cd;
  if (!ReadDirectory(zip, in, &size, &cd, why)) return false;
  for (size_t p = 0; p + 46 <= cd.size() && Le32(&cd[p]) == 0x02014B50;) {
    const uint16_t method = Le16(&cd[p + 10]);
    const uint32_t crc = Le32(&cd[p + 16]), csize = Le32(&cd[p + 20]), usize = Le32(&cd[p + 24]);
    const uint16_t name_len = Le16(&cd[p + 28]), extra_len = Le16(&cd[p + 30]);
    const uint16_t comment_len = Le16(&cd[p + 32]);
    const uint32_t local = Le32(&cd[p + 42]);
    if (p + 46 + name_len > cd.size()) break;
    const std::string_view name(reinterpret_cast<const char*>(&cd[p + 46]), name_len);
    p += 46 + name_len + extra_len + comment_len;
    if (name != member) continue;
    constexpr uint32_t kMaxMember = 256u << 20;  // far above any art image
    if (uint64_t(local) + 30 + csize > size || usize > kMaxMember) {
      *why = "member sizes past the file";
      return false;
    }
    uint8_t header[30];
    in.seekg(local);
    in.read(reinterpret_cast<char*>(header), 30);
    if (!in || Le32(header) != 0x04034B50) {
      *why = "bad local header";
      return false;
    }
    in.seekg(std::streamoff(local + 30 + Le16(header + 26) + Le16(header + 28)));
    std::vector<uint8_t> data(csize);
    in.read(reinterpret_cast<char*>(data.data()), csize);
    if (!in) {
      *why = "short read";
      return false;
    }
    out->assign(usize, 0);
    if (method == 0) {
      if (csize != usize) {
        *why = "stored sizes differ";
        return false;
      }
      *out = std::move(data);
    } else if (method == 21) {
      std::vector<uint8_t> stream;
      stream.reserve(data.size());
      // Until the frames add up to the member's size (bytes after the last chunk are padding).
      size_t produced = 0;
      for (size_t s = 0; s + 2 <= data.size() && produced < usize;) {
        uint32_t chunk;
        if (data[s] == 0xFF) {
          if (s + 5 > data.size()) {
            *why = "truncated chunk";
            return false;
          }
          produced += uint32_t(data[s + 1]) << 8 | data[s + 2];
          chunk = uint32_t(data[s + 3]) << 8 | data[s + 4];
          s += 5;
        } else {
          produced += 0x8000;
          chunk = uint32_t(data[s]) << 8 | data[s + 1];
          s += 2;
        }
        if (!chunk || s + chunk > data.size()) {
          *why = fmt::format("bad chunk at {} of {}", s, data.size());
          return false;
        }
        stream.insert(stream.end(), data.begin() + std::ptrdiff_t(s),
                      data.begin() + std::ptrdiff_t(s + chunk));
        s += chunk;
      }
      if (const int r = lzx_decompress(stream.data(), stream.size(), out->data(), out->size(),
                                       1u << 17, nullptr, 0);
          r != 0) {
        *why = fmt::format("LZX error {}", r);
        return false;
      }
    } else {
      *why = fmt::format("method {}", method);
      return false;
    }
    if (Crc32(*out) != crc) {
      *why = fmt::format("CRC {:08X}, the directory says {:08X}", Crc32(*out), crc);
      return false;
    }
    return true;
  }
  *why = "no such member";
  return false;
}

// An .xds (52-byte D3DBaseTexture header, the Xenos fetch constant in its last six dwords at
// 0x1C, then the texture as the GPU reads it; scripts\data\xds.py): the base level of a plain 2D
// 8_8_8_8 texture, endian-swapped, untiled and swizzled to R, G, B, A.
bool DecodeXds(const std::vector<uint8_t>& xds, Image* out) {
  if (xds.size() < 0x34) return false;
  uint32_t f[6];
  for (int i = 0; i < 6; ++i) f[i] = Be32(&xds[0x1C + 4 * i]);
  const bool tiled = (f[0] >> 31) & 1;
  const uint32_t pitch = ((f[0] >> 22) & 0x1FF) << 5;
  const uint32_t format = f[1] & 0x3F, endian = (f[1] >> 6) & 3;
  const uint32_t base = (f[1] >> 12) << 12;
  const uint32_t dimension = (f[5] >> 9) & 3;
  const uint32_t width = (f[2] & 0x1FFF) + 1, height = ((f[2] >> 13) & 0x1FFF) + 1;
  uint32_t swizzle[4];
  for (int i = 0; i < 4; ++i) swizzle[i] = ((f[3] >> 1) >> (3 * i)) & 7;
  if ((format != 6 && format != 14 && format != 50) || dimension != 1 || ((f[1] >> 10) & 1)) {
    return false;
  }
  const uint32_t pitch_texels = (std::max(pitch, width) + 31) & ~31u;
  const uint32_t rows = (height + 31) & ~31u;
  const size_t level = ((size_t(pitch_texels) * 4 * rows) + 4095) & ~size_t(4095);
  const size_t start = 0x34 + base;
  if (start + level > xds.size()) return false;
  out->width = width;
  out->height = height;
  out->rgba.assign(size_t(width) * height * 4, 0);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const size_t offset =
          tiled ? size_t(rex::graphics::texture_util::GetTiledOffset2D(int32_t(x), int32_t(y),
                                                                       pitch_texels, 2))
                : (size_t(y) * pitch_texels + x) * 4;
      const uint8_t* s = &xds[start + offset];
      uint8_t c[4];
      if (endian == 2) {  // 8in32
        c[0] = s[3], c[1] = s[2], c[2] = s[1], c[3] = s[0];
      } else if (endian == 1) {  // 8in16
        c[0] = s[1], c[1] = s[0], c[2] = s[3], c[3] = s[2];
      } else if (endian == 3) {  // 16in32
        c[0] = s[2], c[1] = s[3], c[2] = s[0], c[3] = s[1];
      } else {
        std::memcpy(c, s, 4);
      }
      uint8_t* d = &out->rgba[(size_t(y) * width + x) * 4];
      for (int i = 0; i < 4; ++i) d[i] = swizzle[i] < 4 ? c[swizzle[i]] : (swizzle[i] == 5 ? 255 : 0);
    }
  }
  return true;
}

// The child of `dir` named `name` in any case (the disc's folders are "Media\UI"; Linux file names keep
// their case, so "media" was not found there: the Steam Deck test), else dir / name.
fs::path ChildAnyCase(const fs::path& dir, std::string_view name) {
  std::error_code ec;
  if (fs::exists(dir / std::string(name), ec)) return dir / std::string(name);
  for (const auto& e : fm4::FolderEntries(dir)) {
    const std::string n = fm4::PathText(e.path().filename());
    if (n.size() == name.size() &&
        std::equal(n.begin(), n.end(), name.begin(), [](char a, char b) {
          return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        })) {
      return e.path();
    }
  }
  return dir / std::string(name);
}

// The game's Media\UI folder under game_data_root, found once.
const fs::path& UiFolder() {
  static const fs::path folder = ChildAnyCase(ChildAnyCase(install_paths::GameDataRoot(), "Media"), "UI");
  return folder;
}

// Every car's picture (a member "...Thumbnails/Thumbnail_<car id>.xds"), found once: the disc's in Textures.zip, a
// downloaded or ported car's in its package's zip (Media\DLCZips, "<name>_pri_<priority>.zip"; the highest priority
// has it, as the game mounts them).
struct PictureAt {
  fs::path zip;
  std::string member;
  int priority = -1;
};

std::map<uint32_t, PictureAt> FindCarPictures() {
  std::map<uint32_t, PictureAt> found;
  auto add = [&](const fs::path& zip, int priority) {
    std::ifstream in;
    uint64_t size = 0;
    std::vector<uint8_t> cd;
    std::string why;
    if (!ReadDirectory(zip, in, &size, &cd, &why)) return;
    constexpr std::string_view kName = "Thumbnail_";
    for (size_t p = 0; p + 46 <= cd.size() && Le32(&cd[p]) == 0x02014B50;) {
      const uint16_t name_len = Le16(&cd[p + 28]);
      if (p + 46 + name_len > cd.size()) break;
      const std::string_view name(reinterpret_cast<const char*>(&cd[p + 46]), name_len);
      p += 46 + name_len + Le16(&cd[p + 30]) + Le16(&cd[p + 32]);
      const size_t at = name.rfind(kName);
      if (at == std::string_view::npos || !name.ends_with(".xds")) continue;
      uint32_t id = 0;
      size_t i = at + kName.size();
      for (; i < name.size() && name[i] >= '0' && name[i] <= '9' && id < 1000000; ++i) id = id * 10 + uint32_t(name[i] - '0');
      if (i == at + kName.size() || name[i] != '.') continue;
      PictureAt& picture = found[id];
      if (priority > picture.priority) picture = {zip, std::string(name), priority};
    }
  };
  add(ChildAnyCase(UiFolder(), "Textures.zip"), 0);
  const fs::path packages = install_paths::ContentRootPath() / "0000000000000000" / "4D530910" / "00000002";
  for (const auto& package : fm4::FolderEntries(packages)) {
    for (const auto& zip : fm4::FolderEntries(ChildAnyCase(ChildAnyCase(package.path(), "Media"), "DLCZips"))) {
      const std::string name = fm4::PathText(zip.path().filename());
      const size_t at = name.rfind("_pri_");
      if (at == std::string::npos || !name.ends_with(".zip") || name.starts_with("StringTables")) continue;
      add(zip.path(), 1 + std::atoi(name.c_str() + at + 5));
    }
  }
  REXLOG_INFO("[ui art] {} car pictures found", found.size());
  return found;
}

}  // namespace

bool LoadCarPicture(uint32_t car_id, Image* out) {
  static const std::map<uint32_t, PictureAt> pictures = FindCarPictures();
  const auto it = pictures.find(car_id);
  if (it == pictures.end()) return false;
  std::vector<uint8_t> xds;
  std::string why = "unreadable";
  if (!ReadMember(it->second.zip, it->second.member, &xds, &why) || !DecodeXds(xds, out)) {
    REXLOG_WARN("[ui art] car {}'s picture: not read from {}: {}", car_id, fm4::PathText(it->second.zip), why);
    return false;
  }
  return true;
}

bool ReadUiZipMember(std::string_view zip_name, std::string_view member, std::vector<uint8_t>* out) {
  const fs::path zip = ChildAnyCase(UiFolder(), zip_name);
  std::string why = "unreadable";
  if (!ReadMember(zip, member, out, &why)) {
    REXLOG_WARN("[ui art] {}: not read from {}: {}", member, fm4::PathText(zip), why);
    return false;
  }
  return true;
}

bool LoadUiTexture(std::string_view member, Image* out) {
  const fs::path zip = ChildAnyCase(UiFolder(), "Textures.zip");
  std::vector<uint8_t> xds;
  std::string why = "unreadable";
  if (!ReadMember(zip, member, &xds, &why)) {
    REXLOG_WARN("[ui art] {}: not read from {}: {}", member, fm4::PathText(zip), why);
    return false;
  }
  if (!DecodeXds(xds, out)) {
    REXLOG_WARN("[ui art] {}: not a plain 2D 8_8_8_8 texture", member);
    return false;
  }
  REXLOG_INFO("[ui art] {}: {}x{}", member, out->width, out->height);
  return true;
}

}  // namespace fm4::game_ui_art
