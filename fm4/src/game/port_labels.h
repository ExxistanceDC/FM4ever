// ENHANCEMENTS > SOURCE GAME LABELS: a ported car's tile in the car lists
// shows the game it comes from (FM3, FH, FH2, F&F, FM2023; FM7 and FH5 once shipped) in FM4's font A, dark grey,
// centred at the top of the tile on the row of the game's own badges. The arcade cars and FM4's own cars, its DLC
// included, have none. The pure part (the labels, the lookup, the placement) is here, unit-tested by
// port_labels_test.cpp; the hooks are game\port_labels.cpp, the pictures gpu\port_label_art.cpp.
//
// How the label gets on the tile: every car tile is a CAR_BUTTON control (scene 108_c_buy_carselect: the strip's
// CAR_LIST_ITEM_n and the grid view's CAR_GRID_ITEMn; 700_kinect_car_select's too). Its ICON_LG quad covers the whole
// tile (a 100-unit quad at scale 2.2 x 1.23) and is hidden on car rows (the game shows it, with a picture of its
// own, only on the strip's non-car tiles). For a ported car the hook gives that quad a texture of the game's that no
// scene and no code names (one per label, kLabels' member) and shows it; the renderer draws the label picture
// (made at start-up from FM4's own font A) in place of that texture (a wide-art replacement, as the keyboard's long
// key in the help bars). Being an element of the tile, it moves, scrolls, dims and fades with the tile, goes when
// the tile goes, sits under pop-ups and blurs with the frame under the guide.
#pragma once

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include <fm4setup/json.h>

namespace fm4::port_labels {

struct Label {
  const char* game;    // the registries' "game" or "label" key (content\inventory.json ports, scripts\data\newer_cars*.json)
  const char* text;    // what the tile shows
  const char* member;  // the signal texture: a member of the game's Media\UI\Textures.zip that nothing else draws
};

// One texture per label (the renderer tells the labels apart by the texture drawn). The Tools\Test_UV* pictures
// (128 x 128 DXT1) and OrientationTest (4 x 4) are in Textures.zip but named by no UI scene (UI.zip), by no string
// of default.xex and by nothing in the database (checked).
inline constexpr Label kLabels[] = {
    {"fm3", "FM3", "Tools/Test_UVX0.xds"},      {"fh1", "FH", "Tools/Test_UVX1.xds"},
    {"fh2", "FH2", "Tools/Test_UVY0.xds"},      {"fh2ff", "F&F", "Tools/Test_UVY1.xds"},
    {"fm2023", "FM2023", "Tools/Test_UVZ0.xds"}, {"fm7", "FM7", "Tools/Test_UVZ1.xds"},
    {"fh5", "FH5", "OrientationTest.xds"},





};
inline constexpr int kLabelCount = int(std::size(kLabels));

// The label of a source game, or -1 (the arcade cars' "arcade", FM4's own, anything not listed).
inline int LabelOf(std::string_view game) {
  for (int i = 0; i < kLabelCount; ++i) {
    if (game == kLabels[i].game) return i;
  }
  return -1;
}

// The guest path that loads a label's texture ("Tools/Test_UVX0.xds" -> "GAME:\Media\UI\Textures\Tools\
// Test_UVX0.tga"): the form of the car tiles' own badge paths (0x8204BCE8, "GAME:\Media\UI\Textures\UI4\BuyCar\
// %s.tga"), which the game finds as UI4/BuyCar/<name>.xds in Textures.zip.
inline std::string GuestPath(std::string_view member) {
  std::string path = "GAME:\\Media\\UI\\Textures\\";
  for (char c : member.substr(0, member.rfind('.'))) path += c == '/' ? '\\' : c;
  return path + ".tga";
}

inline std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// Ported cars by media name (lower case) -> label.
struct Table {
  std::unordered_map<std::string, int> labels;
};

// The cars of one registry array (inventory.json's "ports", a newer-cars registry's "cars"): every object with a
// "media" and a "label" or else a "game" that has a label. Returns how many were added; a car listed again takes the
// later label.
inline size_t AddCars(const fm4setup::JsonValue& root, std::string_view array, Table& table) {
  const fm4setup::JsonValue* cars = root.Find(array);
  if (!cars || !cars->IsArray()) return 0;
  size_t added = 0;
  for (const fm4setup::JsonValue& car : cars->array) {
    if (!car.IsObject()) continue;
    const std::string media = car.Str("media");
    const std::string own = car.Str("label");
    const int label = LabelOf(own.empty() ? car.Str("game") : own);
    if (media.empty() || label < 0) continue;
    table.labels[Lower(media)] = label;
    ++added;
  }
  return added;
}

inline int Find(const Table& table, std::string_view media) {
  const auto it = table.labels.find(Lower(media));
  return it == table.labels.end() ? -1 : it->second;
}

// The picture's geometry, in the scene's 1280 x 720 units:
// the ICON_LG quad is the tile (220 x 123); the badges are 30-unit squares whose top is 3.5 units below the quad's
// top (Icon_1 at y 58 with its pivot at its top-left corner, the quad's top at 61.5), so their row's centre is 18.5
// units down; the text is font A at an em of 19 units, its capitals centred on that row, its ink centred across.
inline constexpr float kTileWidth = 220.0f, kTileHeight = 123.0f;
inline constexpr float kRowCentre = 18.5f;
inline constexpr float kEm = 19.0f;
inline constexpr uint8_t kGrey = 52;  // RGB 52, 52, 52
// Pixels per unit: the tile drawn 440 x 246 at 1440 lines, a little reduced at 720 / 800 and enlarged at 2160.
inline constexpr int kArtScale = 2;

struct Placement {
  int width = 0, height = 0;  // the picture
  float em = 0;               // font size in pixels
  float pen_x = 0;            // the text's origin
  float baseline = 0;
};

// Where text whose ink spans [ink_left, ink_right) pixels from its origin and whose capitals are `cap_px` tall goes.
inline Placement Place(float ink_left, float ink_right, float cap_px, int scale = kArtScale) {
  Placement p;
  p.width = int(std::lround(kTileWidth * float(scale)));
  p.height = int(std::lround(kTileHeight * float(scale)));
  p.em = kEm * float(scale);
  p.pen_x = std::round(float(p.width) * 0.5f - (ink_left + ink_right) * 0.5f);
  p.baseline = std::round(kRowCentre * float(scale) + cap_px * 0.5f);
  return p;
}

// A texture's base level as the GPU tiles it and the renderer hashes it: pitch and rows in blocks rounded up to 32,
// the whole rounded up to 4 KB; 0 for a Xenos format this does not know (8_8_8_8 6 / 50, DXT1 18 / 51, DXT2_3
// 19 / 52, DXT4_5 20 / 53). E3_Arrow, 15 x 21 8_8_8_8: 4096 (its XXH3 is the renderer's kPromptLongKeyHash).
inline size_t BaseLevelBytes(uint32_t format, uint32_t width, uint32_t height) {
  uint32_t block = 1, bytes = 0;
  if (format == 6 || format == 50) {
    bytes = 4;
  } else if (format == 18 || format == 51) {
    block = 4, bytes = 8;
  } else if (format == 19 || format == 52 || format == 20 || format == 53) {
    block = 4, bytes = 16;
  } else {
    return 0;
  }
  const size_t across = ((size_t(width) + block - 1) / block + 31) & ~size_t(31);
  const size_t down = ((size_t(height) + block - 1) / block + 31) & ~size_t(31);
  return (across * down * bytes + 4095) & ~size_t(4095);
}

// A scene element's name as the element tree keeps it at its +0: the 32-bit hash h = h * 0x1003F + c over the name
// and its NUL (the path walk sub_82998480's form, as the .bgf stores it).
constexpr uint32_t SceneNameHash(std::string_view name) {
  uint32_t h = 0;
  for (char c : name) h = h * 0x1003Fu + uint32_t(int32_t(static_cast<signed char>(c)));
  return h * 0x1003Fu;
}

// A guest MSVC std::string (big-endian, 32-bit): the characters inline at +0 while the capacity (+0x14) is under 16,
// else at the pointer at +0; the size at +0x10 (the database record set's GetText returns one).
inline std::string GuestString(const uint8_t* base, uint32_t string, uint32_t limit = 256) {
  auto load32 = [base](uint32_t a) {
    return uint32_t(base[a]) << 24 | uint32_t(base[a + 1]) << 16 | uint32_t(base[a + 2]) << 8 | uint32_t(base[a + 3]);
  };
  const uint32_t size = load32(string + 0x10), capacity = load32(string + 0x14);
  if (size > capacity || size > limit) return std::string();
  const uint32_t data = capacity >= 16 ? load32(string) : string;
  if (capacity >= 16 && (data < 0x00010000u || data >= 0xE0000000u)) return std::string();
  return std::string(reinterpret_cast<const char*>(base + data), size);
}

// The label pictures the renderer has (bit i = kLabels[i]): set once by gpu\port_label_art.cpp at start-up. A label
// whose picture could not be made is never put on a tile (the signal texture itself would show).
void SetArtReady(uint32_t mask);
uint32_t ArtReady();

// Reads the ported cars' source games (bin\inventory.json; in a tree with the unreleased features also the
// unreleased registry of the source tree it was built from). Start-up, once (gpu\port_label_art.cpp).
void LoadSources();

}  // namespace fm4::port_labels
