// Unit test of the color settings' rules (game\color_settings_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_color_settings_test
//   out\fm4\fm4_color_settings_test.exe          (exit code 0 = every case passed)
#include <cstdio>

#include "game/color_settings_rules.h"

using namespace fm4::color_settings;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

constexpr uint32_t kCar = 0x40000000, kOther = 0x41000000;
Settings In(uint32_t resource, bool colored) { return {resource, true, colored}; }
Settings Out(uint32_t resource) { return {resource, false, false}; }

// One change on a car that is drawn while the new settings are read in, then once they are: whether all of it was recorded.
bool One(bool before, bool after) {
  Pending p;
  p.Change(kCar, In(1, before), 2);
  Check(p.Size() == 1, "a change is noted");
  Check(!p.Draw(kCar, Out(2)) && !p.Draw(kCar, Out(2)), "nothing while they are read in");
  const bool record = p.Draw(kCar, In(2, after));
  Check(p.Empty() && !p.Draw(kCar, In(2, after)), "done once");
  return record;
}

}  // namespace

int main() {
  Check(IsColorFile("game:\\media\\cars\\fer_f50_95\\colorshadersettings1.xml"), "a color file");
  Check(IsColorFile("Game:/Media/Cars/X/ColorShaderSettings12_slod.xml"), "capitals, slashes, _slod");
  Check(!IsColorFile("game:\\media\\cars\\fer_f50_95\\shadersettings.xml"), "the car's own file");
  Check(!IsColorFile("game:\\media\\cars\\colorshadersettings1\\shadersettings.xml"), "a folder of that name");
  Check(!IsColorFile("colorshadersettings") && !IsColorFile("colorshadersettings.xml") && !IsColorFile(""), "no number");

  Check(One(true, false), "red to yellow");
  Check(One(false, true), "yellow to red");
  Check(One(true, true), "red to dark red");
  Check(!One(false, false), "a car without color files: left alone");
  {  // as in the game: the old settings are gone when the change is seen (the player's F50)
    Pending p;
    const auto to = [&p](uint32_t resource, bool colored, uint32_t model = 7) {
      Settings now = In(resource, colored);
      now.model = model;
      p.Change(kCar, Settings{}, resource, model);
      return p.Draw(kCar, now);
    };
    Check(to(2, true), "old settings gone: the first change");
    Check(to(3, false), "old settings gone: red to yellow");
    Check(!to(4, false), "old settings gone: yellow to another without a file");
    Check(to(2, true) && to(3, false), "old settings gone: and round again");
    Check(to(5, false, 8), "another model: not known, recorded once");
    Check(!to(6, false, 8), "then left alone");
    p.Change(kCar, Settings{}, 0);
    Check(to(6, false, 8), "a model gone: the next one is not known");
  }
  {  // the paint shop, from the player's log: the first custom color's settings come and go between two draws, the next
     // swatches have the same files
    Pending p;
    const auto at = [](uint32_t resource, bool loaded, bool colored) { return Settings{resource, loaded, colored, 7}; };
    const Settings none = at(0, false, false);
    p.Change(kCar, none, 2, 7);
    Check(p.Draw(kCar, none) && p.Empty(), "used between two draws: recorded");
    for (int i = 0; i < 16; ++i) p.Change(kCar, none, 0, 7);
    Check(p.Empty() && !p.Draw(kCar, none), "more swatches with the same files: nothing");
    p.Change(kCar, none, 3, 7);
    Check(p.Draw(kCar, at(3, true, true)), "back to the car's own red: recorded");
    p.Change(kCar, none, 2, 7);
    p.Change(kCar, none, 0, 7);
    Check(p.Size() == 1 && p.Draw(kCar, none) && p.Empty(), "a second swatch before the first draw: still recorded");
    p.Change(kCar, none, 2, 7);
    Check(!p.Draw(kCar, Settings{0, false, false, 8}) && p.Empty(), "another model, its settings gone: dropped");
    p.Change(kCar, none, 2, 7);
    Check(!p.Draw(kCar, Settings{}) && p.Empty(), "no model any more: dropped");
  }
  {  // passed faster than they are read in: one recording, for the last one
    Pending p;
    p.Change(kCar, In(1, true), 2);
    p.Change(kCar, Out(2), 3);
    Check(p.Size() == 1 && !p.Draw(kCar, Out(3)), "passed quickly: still one change");
    Check(p.Draw(kCar, In(3, false)) && p.Empty(), "passed quickly: recorded for the last color");
  }
  {
    Pending p;
    p.Change(kCar, In(1, false), 2);
    p.Change(kCar, Out(2), 3);
    Check(!p.Draw(kCar, In(3, false)) && p.Empty(), "passed quickly without files: left alone");
  }
  {  // through a color whose settings came in without the car being drawn
    Pending p;
    p.Change(kCar, In(1, false), 2);
    p.Change(kCar, In(2, true), 3);
    Check(p.Draw(kCar, In(3, false)), "through a color that was in: recorded");
  }
  {  // away and back before the first came in
    Pending p;
    p.Change(kCar, In(1, true), 2);
    p.Change(kCar, Out(2), 1);
    Check(p.Draw(kCar, In(1, true)) && p.Empty(), "away and back: never left behind");
  }
  {
    Pending p;
    p.Change(kCar, In(1, true), 1);
    Check(p.Empty(), "the same settings: nothing");
    p.Change(kCar, Settings{}, 0);
    p.Change(kCar, In(1, true), 0);
    Check(p.Empty(), "no model: nothing");
    p.Change(kCar, In(1, true), 2);
    p.Change(kCar, Out(2), 2);
    Check(p.Size() == 1 && p.Draw(kCar, In(2, false)), "the same change twice: still one");
  }
  {  // split screen, or a thumbnail beside the car
    Pending p;
    p.Change(kCar, In(1, true), 2);
    p.Change(kOther, In(5, false), 6);
    Check(p.Size() == 2 && !p.Draw(kOther, In(6, false)) && p.Size() == 1 && p.Draw(kCar, In(2, false)) && p.Empty(),
          "two cars, each its own");
  }
  {
    Pending p;
    p.Change(kCar, In(1, true), 2);
    Check(!p.Draw(kCar, In(9, true)) && p.Empty(), "another model in the meantime: dropped");
  }
  {
    Pending p;
    p.Change(kCar, In(1, true), 2);
    int draws = 0, records = 0;
    for (; !p.Empty() && draws < 100000; ++draws) records += p.Draw(kCar, Out(2));
    Check(p.Empty() && records == 1, "settings that never come in: recorded once, then given up");
    for (uint32_t i = 0; i < 1000; ++i) p.Change(kCar + i * 16, In(1, true), 2);
    Check(p.Size() <= 16, "cars that are never drawn: the list stays short");
  }
  std::printf(g_failed ? "%d case(s) failed\n" : "color settings rules: all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
