// Unit test of the loading screen's time-of-day label sidecar (game\time_of_day_labels.h): built only
// when asked for, then run:
//   cmake --build out\fm4 --target fm4_time_of_day_labels_test
//   out\fm4\fm4_time_of_day_labels_test.exe        (exit code 0 = every case passed)
#include <cstdint>
#include <cstdio>

#include "game/time_of_day_labels.h"

using namespace fm4::time_of_day_labels;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

void Hashes() {
  // EnvironmentTimeOfDay row 6's Description, FM4's own "Morning": "_&2495082171" (0x94B7EEBB) in the database
  Expect("table hash", KeyHash("EnvironmentTimeOfDay"), 0x94B7);
  Expect("IDS_Description_6", LabelId(KeyHash("IDS_Description_6")), 2495082171ll);
  Expect("case", KeyHash("ids_description_6"), KeyHash("IDS_Description_6"));
}

void Parse() {
  const char* file =
      "<?xml version=\"1.0\" ?>\r\n<TimeOfDayLabels>\r\n"
      "  <Track Id=\"1001\" Description=\"IDS_Description_Dusk\"/>\r\n"
      "  <Track Id=\"1002\" Description=\"IDS_Description_Dusk\"/>\r\n"
      "  <Track Id=\"x\" Description=\"IDS_Bad\"/>\r\n"          // no numeric id
      "  <Track Id=\"1003\"/>\r\n"                               // no description
      "  <Track Id=\"0\" Description=\"IDS_Zero\"/>\r\n"         // id 0
      "  <Tracks Id=\"1004\" Description=\"IDS_Other\"/>\r\n"    // another element
      "  <Track  Description=\"IDS_Description_Dawn\" Id=\"1005\" />\r\n"
      "</TimeOfDayLabels>\r\n";
  const std::vector<Label> l = ParseLabels(file);
  Expect("entries", static_cast<long long>(l.size()), 3);
  Expect("1001", KeyFor(l, 1001), KeyHash("IDS_Description_Dusk"));
  Expect("1002", KeyFor(l, 1002), KeyHash("IDS_Description_Dusk"));
  Expect("1005 (attributes in any order)", KeyFor(l, 1005), KeyHash("IDS_Description_Dawn"));
  Expect("1003 (no description)", KeyFor(l, 1003), -1);
  Expect("1004 (another element)", KeyFor(l, 1004), -1);
  Expect("not listed", KeyFor(l, 37), -1);
  Expect("no root", static_cast<long long>(ParseLabels("<Track Id=\"1\" Description=\"IDS_A\"/>").size()), 0);
  Expect("empty", static_cast<long long>(ParseLabels("").size()), 0);
  // a later entry wins (a package's file read after the disc's)
  std::vector<Label> two = ParseLabels("<TimeOfDayLabels><Track Id=\"7\" Description=\"IDS_A\"/></TimeOfDayLabels>");
  for (const Label& x : ParseLabels("<TimeOfDayLabels><Track Id=\"7\" Description=\"IDS_B\"/></TimeOfDayLabels>")) {
    two.push_back(x);
  }
  Expect("later wins", KeyFor(two, 7), KeyHash("IDS_B"));
  Expect("no entries", KeyFor({}, 7), -1);
}

}  // namespace

int main() {
  Hashes();
  Parse();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("time of day labels: every case passed\n");
  return 0;
}
