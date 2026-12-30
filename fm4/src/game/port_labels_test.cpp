// Unit test of the source game labels' pure part (game\port_labels.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_port_labels_test
//   out\fm4\fm4_port_labels_test.exe        (exit code 0 = every case passed)
// With FM4_PORT_LABELS_INVENTORY (the build gives it content\inventory.json) the released ports' labels are counted.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "game/port_labels.h"

using namespace fm4::port_labels;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

void ExpectText(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got '%s', want '%s'\n", what, got.c_str(), want.c_str());
}

void Labels() {
  ExpectText("fm3", kLabels[LabelOf("fm3")].text, "FM3");
  ExpectText("fh1", kLabels[LabelOf("fh1")].text, "FH");
  ExpectText("fh2", kLabels[LabelOf("fh2")].text, "FH2");
  ExpectText("fh2ff", kLabels[LabelOf("fh2ff")].text, "F&F");
  ExpectText("fm2023", kLabels[LabelOf("fm2023")].text, "FM2023");
  ExpectText("fm7", kLabels[LabelOf("fm7")].text, "FM7");
  ExpectText("fh5", kLabels[LabelOf("fh5")].text, "FH5");



  // No label: the arcade cars, FM4's own, FM1, anything else.
  for (const char* game : {"arcade", "fm4", "fm1", "", "FM3"}) Expect(game, LabelOf(game), -1);
  // Every label has a texture of its own.
  for (int i = 0; i < kLabelCount; ++i) {
    for (int j = i + 1; j < kLabelCount; ++j) Expect("distinct textures", std::string(kLabels[i].member) == kLabels[j].member, 0);
  }
  ExpectText("guest path", GuestPath("Tools/Test_UVX0.xds"), "GAME:\\Media\\UI\\Textures\\Tools\\Test_UVX0.tga");
  ExpectText("guest path, root", GuestPath("OrientationTest.xds"), "GAME:\\Media\\UI\\Textures\\OrientationTest.tga");
}

void Lookup() {
  const char* text =
      "{\"ports\": ["
      " {\"media\": \"FER_458Spider_12\", \"game\": \"fh1\"},"
      " {\"media\": \"AUD_R8LMS_09\", \"game\": \"fm3\"},"
      " {\"media\": \"DOD_Charger_70\", \"game\": \"fh2ff\"},"
      " {\"media\": \"MCL_F1_93\", \"game\": \"arcade\"},"       // no label
      " {\"media\": \"\", \"game\": \"fm3\"},"                    // no media
      " {\"game\": \"fh2\"},"                                     // no media
      " \"not an object\""
      "], \"cars\": [{\"media\": \"ACU_NSX_16\", \"game\": \"fm2023\"},"
      " {\"media\": \"AAA_OwnLabel_01\", \"game\": \"fm2023\", \"label\": \"fh5\"},"       // its own label before its game's
      " {\"media\": \"AAA_Unknown_01\", \"game\": \"fm2023\", \"label\": \"nothing\"}]}";  // an unknown label: none
  fm4setup::JsonValue root;
  std::string error;
  Expect("parse", fm4setup::ParseJson(text, root, &error), 1);
  Table table;
  Expect("ports added", (long long)(AddCars(root, "ports", table)), 3);
  Expect("cars added", (long long)(AddCars(root, "cars", table)), 2);
  Expect("no such array", (long long)(AddCars(root, "homespaces", table)), 0);
  Expect("458 Spider", Find(table, "FER_458Spider_12"), LabelOf("fh1"));
  Expect("case", Find(table, "fer_458spider_12"), LabelOf("fh1"));
  Expect("R8 LMS", Find(table, "AUD_R8LMS_09"), LabelOf("fm3"));
  Expect("Charger", Find(table, "DOD_Charger_70"), LabelOf("fh2ff"));
  Expect("NSX", Find(table, "ACU_NSX_16"), LabelOf("fm2023"));
  Expect("own label", Find(table, "AAA_OwnLabel_01"), LabelOf("fh5"));
  Expect("unknown label", Find(table, "AAA_Unknown_01"), -1);
  Expect("arcade", Find(table, "MCL_F1_93"), -1);
  Expect("FM4's own", Find(table, "FER_458Italia_10"), -1);
}

void Inventory() {
#ifdef FM4_PORT_LABELS_INVENTORY
  std::ifstream in(FM4_PORT_LABELS_INVENTORY, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  fm4setup::JsonValue root;
  std::string error;
  Expect("inventory parses", fm4setup::ParseJson(text, root, &error), 1);
  Table table;
  const size_t added = AddCars(root, "ports", table);
  std::map<int, int> by_label;
  for (const auto& [media, label] : table.labels) ++by_label[label];
  std::printf("inventory: %zu ported cars labelled:", added);
  for (const auto& [label, count] : by_label) std::printf(" %s %d", kLabels[label].text, count);
  std::printf("\n");
  // Every port in the list has a source game with a label (the arcade cars are not in "ports").
  const fm4setup::JsonValue* ports = root.Find("ports");
  Expect("every port labelled", (long long)(added), ports && ports->IsArray() ? (long long)(ports->array.size()) : -1);
  // The list: FM3 93, Forza Horizon 61, Forza Horizon 2 15, Fast & Furious 9; FM2023 14 with Hypercar Royalty. A new pack
  // changes the counts; the test then says so.
  Expect("FM3", by_label[LabelOf("fm3")], 93);
  Expect("FH", by_label[LabelOf("fh1")], 61);
  Expect("FH2", by_label[LabelOf("fh2")], 15);
  Expect("F&F", by_label[LabelOf("fh2ff")], 9);
  Expect("FM2023", by_label[LabelOf("fm2023")], 14);
#else
  std::printf("inventory: not given (FM4_PORT_LABELS_INVENTORY), skipped\n");
#endif
}

void Places() {
  // The 1440-line picture: the tile 440 x 246 pixels, em 38.
  const fm4::port_labels::Placement p = Place(1.0f, 59.0f, 25.0f, 2);
  Expect("width", p.width, 440);
  Expect("height", p.height, 246);
  Expect("em", std::lround(p.em), 38);
  // Ink 1..59 (58 wide) centred on x 220: the pen at 220 - 30 = 190, so the ink spans 191..249.
  Expect("pen x", std::lround(p.pen_x), 190);
  // Capitals 25 tall centred on the badges' row (18.5 units = 37 px down): baseline 37 + 12.5 -> 50 (rounded).
  Expect("baseline", std::lround(p.baseline), 50);
  // At 720 lines (scale 1): the tile 220 x 123, the row 18.5 px down.
  const fm4::port_labels::Placement q = Place(0.0f, 20.0f, 12.0f, 1);
  Expect("720 width", q.width, 220);
  Expect("720 height", q.height, 123);
  Expect("720 pen x", std::lround(q.pen_x), 100);
  Expect("720 baseline", std::lround(q.baseline), 25);  // round(18.5 + 6) = 25 (24.5 rounds away from zero)
}

void GuestFacts() {
  Expect("ICON_LG", SceneNameHash("ICON_LG"), 0x80BA329F);
  Expect("BUY_CAR_INFO", SceneNameHash("BUY_CAR_INFO"), 0xB946148E);  // game\paint_name.cpp's, from the .bgf
  // Base levels: E3_Arrow (15 x 21 8_8_8_8_AS_16_16_16_16) 4096 bytes, the Test_UV pictures (128 x 128
  // DXT1_AS_16_16_16_16) and OrientationTest (4 x 4) 8192: their .xds payloads' sizes.
  Expect("E3_Arrow", (long long)(BaseLevelBytes(50, 15, 21)), 4096);
  Expect("Test_UV", (long long)(BaseLevelBytes(51, 128, 128)), 8192);
  Expect("OrientationTest", (long long)(BaseLevelBytes(51, 4, 4)), 8192);
  Expect("106 x 106 DXT5", (long long)(BaseLevelBytes(53, 106, 106)), 16384);
  Expect("1280 x 720 8888", (long long)(BaseLevelBytes(50, 1280, 720)), 1280ll * 736 * 4);
  Expect("unknown format", (long long)(BaseLevelBytes(2, 16, 16)), 0);
  // A guest std::string: inline under 16 characters, else on the heap.
  uint8_t memory[0x200] = {};
  auto put32 = [&memory](uint32_t at, uint32_t v) {
    memory[at] = uint8_t(v >> 24), memory[at + 1] = uint8_t(v >> 16), memory[at + 2] = uint8_t(v >> 8),
    memory[at + 3] = uint8_t(v);
  };
  std::memcpy(memory + 0x10, "ACU_NSX_05", 10);
  put32(0x10 + 0x10, 10);
  put32(0x10 + 0x14, 15);
  ExpectText("inline", GuestString(memory, 0x10), "ACU_NSX_05");
}

}  // namespace

int main() {
  Labels();
  Lookup();
  Inventory();
  Places();
  GuestFacts();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
