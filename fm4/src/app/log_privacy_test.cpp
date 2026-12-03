// Unit test of the log's profile masking (app\log_privacy.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_log_privacy_test
//   out\fm4\fm4_log_privacy_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>
#include <string_view>

#include "app/log_privacy.h"

using namespace fm4::log_privacy;

namespace {

int g_failed = 0;

std::string Masked(std::string_view text, const Profile& p) {
  std::string out;
  return MaskProfile(text, p, out) ? out : std::string(text);
}

void Expect(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s:\n  got  '%s'\n  want '%s'\n", what, got.c_str(), want.c_str());
}

}  // namespace

int main() {
  const Profile p = MakeProfile("E0000A1B2C3D4E5F", "Speed Demon");
  Expect("xuid kept as set", p.xuid, "E0000A1B2C3D4E5F");
  Expect("SDK line", Masked("Signed-in profile: XUID E0000A1B2C3D4E5F, gamertag 'Speed Demon'", p),
         "Signed-in profile: XUID <xuid ..4E5F>, gamertag '<gamertag>'");
  Expect("save folder", Masked("[backup] no saves yet in C:\\x\\content\\E0000A1B2C3D4E5F\\4D530910", p),
         "[backup] no saves yet in C:\\x\\content\\<xuid ..4E5F>\\4D530910");
  Expect("lower case", Masked("e0000a1b2c3d4e5f/4d530910", p), "<xuid ..4E5F>/4d530910");
  Expect("longer hex run untouched", Masked("0E0000A1B2C3D4E5F", p), "0E0000A1B2C3D4E5F");
  Expect("gamertag inside a word untouched", Masked("Speed Demons", p), "Speed Demons");
  Expect("nothing to mask", Masked("[garage] 550 cars", p), "[garage] 550 cars");
  Expect("two of each", Masked("Speed Demon E0000A1B2C3D4E5F Speed Demon E0000A1B2C3D4E5F", p),
         "<gamertag> <xuid ..4E5F> <gamertag> <xuid ..4E5F>");

  const Profile short_xuid = MakeProfile("0x9000006F51A2B", "User");
  Expect("0x and short XUID padded", short_xuid.xuid, "0009000006F51A2B");
  Expect("default gamertag left out", short_xuid.gamertag, "");
  Expect("padded form found", Masked("folder 0009000006F51A2B", short_xuid), "folder <xuid ..1A2B>");
  Expect("User left alone", Masked("User profile", short_xuid), "User profile");

  Expect("not hex", MakeProfile("E00G", "ab").xuid, "");
  Expect("zero XUID", MakeProfile("0000000000000000", "ab").xuid, "");
  Expect("too long", MakeProfile("E0000A1B2C3D4E5F0", "ab").xuid, "");
  Expect("short gamertag left out", MakeProfile("", "ab").gamertag, "");
  std::string untouched = "kept";
  if (MaskProfile("text", MakeProfile("", ""), untouched) || untouched != "kept") {
    ++g_failed;
    std::printf("FAIL an empty profile changed the text\n");
  }
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("log privacy: all cases passed\n");
  return 0;
}
