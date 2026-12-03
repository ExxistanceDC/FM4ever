// Unit test of the log text's privacy rules (setup\core\include\fm4setup\private_text.h):
// built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_private_text_test
//   out\fm4\fm4_private_text_test.exe        (exit code 0 = every case passed)
// The user's folders and name are made-up ones the test sets before the rules are first read.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <fm4setup/private_text.h>

namespace {

int g_failed = 0;

void Expect(const std::string& in, const std::string& want) {
  std::string out;
  const bool changed = fm4setup::PrivateText(in, out);
  const std::string got = changed ? out : in;
  if (got != want || changed != (in != want)) {
    std::printf("FAIL: '%s'\n   got '%s' (%s)\n  want '%s'\n", in.c_str(), got.c_str(),
                changed ? "changed" : "unchanged", want.c_str());
    ++g_failed;
  }
}

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

}  // namespace

int main() {
#ifdef _WIN32
  SetEnv("USERPROFILE", "C:\\Users\\Tester");
  SetEnv("LOCALAPPDATA", "C:\\Users\\Tester\\AppData\\Local");
  SetEnv("APPDATA", "C:\\Users\\Tester\\AppData\\Roaming\\");
  SetEnv("USERNAME", "Tester");
  SetEnv("HOME", "/home/deck");  // as under Wine / Proton

  // The lines testers' logs carried.
  Expect("fm4: normal install; game D:\\Games\\FM4ever\\game, user data \\\\?\\C:\\Users\\Tester\\AppData\\Local\\FM4ever\\user, "
         "cache C:\\Users\\Tester\\AppData\\Local\\FM4ever\\cache",
         "fm4: normal install; game D:\\Games\\FM4ever\\game, user data \\\\?\\%LOCALAPPDATA%\\FM4ever\\user, "
         "cache %LOCALAPPDATA%\\FM4ever\\cache");
  Expect("[upscale] DLSS file: C:\\Users\\Tester\\AppData\\Local\\FM4ever\\dlss\\nvngx_dlss.dll (file version 310.7.128)",
         "[upscale] DLSS file: %LOCALAPPDATA%\\FM4ever\\dlss\\nvngx_dlss.dll (file version 310.7.128)");
  Expect("[streamline] started: plugins from C:\\Users\\Tester\\AppData\\Local\\FM4ever\\dlss and D:\\FM4ever\\bin",
         "[streamline] started: plugins from %LOCALAPPDATA%\\FM4ever\\dlss and D:\\FM4ever\\bin");
  // Other folders, slashes and letter case.
  Expect("[settings] loaded C:/Users/Tester/FM4ever portable/fm4.user.toml",
         "[settings] loaded %USERPROFILE%/FM4ever portable/fm4.user.toml");
  Expect("c:\\users\\tester\\appdata\\roaming\\x.ini", "%APPDATA%\\x.ini");
  Expect("C:\\Users\\Tester", "%USERPROFILE%");
  Expect("(C:\\Users\\Tester).", "(%USERPROFILE%).");
  // Another user whose name starts the same is left alone.
  Expect("C:\\Users\\Testers\\x and C:\\Users\\Tester2", "C:\\Users\\Testers\\x and C:\\Users\\Tester2");
  // The Linux home under Wine.
  Expect("Z:\\home\\deck\\Games\\FM4ever and /home/deck/.steam", "~\\Games\\FM4ever and ~/.steam");
  // The account name before 's.
  Expect("audio endpoint 'Headphones (Tester\xE2\x80\x99s AirPods Pro 2)': 2 ch",
         "audio endpoint 'Headphones (<user>\xE2\x80\x99s AirPods Pro 2)': 2 ch");
  Expect("Tester's DualSense", "<user>'s DualSense");
  Expect("deck's pad", "deck's pad");  // HOME's name is not the account's here
  Expect("the Tester ran; Testerson's; Tester'sx", "the Tester ran; Testerson's; Tester'sx");
  Expect("nothing to see: E:\\Work\\out", "nothing to see: E:\\Work\\out");
  Expect("", "");

  // A log file written in pieces: each line is checked whole.
  const std::filesystem::path file = std::filesystem::temp_directory_path() / "fm4_private_text_test.log";
  {
    fm4setup::PrivateLogFile log(file, std::ios::binary | std::ios::trunc);
    log << "a C:\\Users\\Te" << "ster\\AppData\\Local\\x" << 5 << "\n";
    log << "b " << std::string("C:\\Users\\Tester") << "\nc";
    log.close();
  }
  std::ifstream in(file, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  in.close();
  std::filesystem::remove(file);
  if (text != "a %LOCALAPPDATA%\\x5\nb %USERPROFILE%\nc") {
    std::printf("FAIL: the log file reads '%s'\n", text.c_str());
    ++g_failed;
  }
#else
  SetEnv("HOME", "/home/deck");
  SetEnv("USER", "deck");
  Expect("[settings] loaded /home/deck/.local/share/FM4ever/fm4.user.toml",
         "[settings] loaded ~/.local/share/FM4ever/fm4.user.toml");
  Expect("/home/deckard/x", "/home/deckard/x");
  Expect("deck's AirPods", "<user>'s AirPods");
#endif
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
