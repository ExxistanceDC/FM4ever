// Unit test of the benchmark results' value for a setting that applies from the
// next start (app\next_start_label.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_next_start_label_test
//   out\fm4\fm4_next_start_label_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "app/next_start_label.h"

using namespace fm4::settings;

namespace {

int g_failed = 0;

void Expect(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got.c_str(), want.c_str());
}
void Expect(const char* what, bool got, bool want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %d, want %d\n", what, int(got), int(want));
}

// Descriptions as the menus build them (user_settings.cpp). kFastScene: PC GRAPHICS > FAST SCENE's, an OFF / ON row
// that applied from the next start earlier removed it; kept as the cases' ON / OFF example.
const std::string kFastScene =
    std::string("Draws the 3D scene in one go for a higher frame rate. The picture can differ very slightly "
                "from the Xbox 360's.") +
    kRestartRequired;
const std::string kGraphicsApi =
    std::string("DIRECT3D 12 suits most PCs. VULKAN is for testing: no frame generation, and AMD FSR is its "
                "only upscaling.") +
    kRestartRequired;
const std::string kVsync = "Matches the frame rate to the display's to stop tearing.";

void Mark() {
  Expect("FAST SCENE applies from the next start", AppliesFromNextStart(kFastScene), true);
  Expect("GRAPHICS API applies from the next start", AppliesFromNextStart(kGraphicsApi), true);
  Expect("VSYNC applies at once", AppliesFromNextStart(kVsync), false);
  Expect("empty description", AppliesFromNextStart(""), false);
  Expect("the words alone are not the mark", AppliesFromNextStart("RESTART REQUIRED"), false);
  // The mark is the description's last line; a description that only mentions a restart is not marked.
  Expect("a mention mid-text", AppliesFromNextStart(std::string(kRestartRequired) + " and more"), false);
}

// FAST SCENE switched on in the same session, the run two-band.
void SwitchedThisSession() {
  Expect("FAST SCENE saved ON, ran OFF", ResultValue("ON", "OFF", kFastScene), "OFF (ON AFTER A RESTART)");
  Expect("FAST SCENE saved OFF, ran ON", ResultValue("OFF", "ON", kFastScene), "ON (OFF AFTER A RESTART)");
  Expect("GRAPHICS API saved VULKAN, ran DIRECT3D 12", ResultValue("VULKAN", "DIRECT3D 12", kGraphicsApi),
         "DIRECT3D 12 (VULKAN AFTER A RESTART)");
}

// After a restart (or never changed): the plain value.
void Unchanged() {
  Expect("FAST SCENE ON after a restart", ResultValue("ON", "ON", kFastScene), "ON");
  Expect("FAST SCENE OFF", ResultValue("OFF", "OFF", kFastScene), "OFF");
  Expect("GRAPHICS API", ResultValue("DIRECT3D 12", "DIRECT3D 12", kGraphicsApi), "DIRECT3D 12");
}

// A row that applies at once runs with its saved value: never a note, whatever the start had.
void AtOnce() {
  Expect("VSYNC changed since the start", ResultValue("OFF", "ON", kVsync), "OFF");
  Expect("VSYNC", ResultValue("ON", "ON", kVsync), "ON");
}

// No start value known (no row to compare with): the saved value as before.
void NoStart() { Expect("no start value", ResultValue("ON", "", kFastScene), "ON"); }

}  // namespace

int main() {
  Mark();
  SwitchedThisSession();
  Unchanged();
  AtOnce();
  NoStart();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
