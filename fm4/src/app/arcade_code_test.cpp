// Unit test of the arcade unlock codes' reader (app\arcade_code.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_arcade_code_test
//   out\fm4\fm4_arcade_code_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "app/arcade_code.h"

using namespace fm4::arcade_code;

namespace {

int g_failed = 0;

// A press as a test writes it: what is held, for how long, then the pause after it (nothing held).
struct Step {
  Input input;
  double hold = 0.1;
  double pause = 0.2;
};

Input Buttons(uint16_t b) {
  Input in;
  in.buttons = b;
  return in;
}
Input Stick(int16_t x, int16_t y) {
  Input in;
  in.left_x = x;
  in.left_y = y;
  return in;
}
Input Triggers(uint8_t lt, uint8_t rt) {
  Input in;
  in.left_trigger = lt;
  in.right_trigger = rt;
  return in;
}

const Input kUpPad = Buttons(kDpadUp), kDownPad = Buttons(kDpadDown), kLeftPad = Buttons(kDpadLeft),
            kRightPad = Buttons(kDpadRight);
const Input kBumpers = Buttons(kLeftShoulder | kRightShoulder);
const Input kBothTriggers = Triggers(255, 255);

// Plays the steps at 60 frames a second from an idle pad; the codes completed, in order.
std::vector<Code> Play(std::initializer_list<Step> steps, Reader* reader = nullptr) {
  Reader local;
  Reader& r = reader ? *reader : local;
  std::vector<Code> codes;
  double t = 100.0;
  constexpr double kFrame = 1.0 / 60.0;
  auto run = [&](const Input& in, double seconds) {
    for (double end = t + seconds; t < end; t += kFrame) {
      const Code c = r.Feed(t, in);
      if (c != Code::kNone) codes.push_back(c);
    }
  };
  run(Input{}, 0.1);
  for (const Step& s : steps) {
    run(s.input, s.hold);
    run(Input{}, s.pause);
  }
  return codes;
}

const char* Name(Code c) {
  return c == Code::kScud ? "scud" : c == Code::kDaytona ? "daytona" : "none";
}

void Expect(const char* name, const std::vector<Code>& got, std::initializer_list<Code> want) {
  const std::vector<Code> w(want);
  if (got == w) {
    std::printf("ok    %s\n", name);
    return;
  }
  ++g_failed;
  std::string g, e;
  for (Code c : got) g += std::string(g.empty() ? "" : ",") + Name(c);
  for (Code c : w) e += std::string(e.empty() ? "" : ",") + Name(c);
  std::printf("FAIL  %s: got [%s], want [%s]\n", name, g.c_str(), e.c_str());
}

}  // namespace

int main() {
  // Both codes, D-pad, the pair pressed in the same frame.
  Expect("scud, d-pad", Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}), {Code::kScud});
  Expect("daytona, d-pad",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBothTriggers}}), {Code::kDaytona});
  // The left stick, pushed fully and released between steps.
  Expect("daytona, left stick",
         Play({{Stick(0, 32767)}, {Stick(0, -32768)}, {Stick(-32768, 0)}, {Stick(32767, 0)}, {kBothTriggers}}),
         {Code::kDaytona});
  // A stick pushed diagonally counts by its stronger axis.
  Expect("scud, stick a little off its axis",
         Play({{Stick(9000, 30000)}, {Stick(-6000, -30000)}, {Stick(-30000, 9000)}, {Stick(30000, -9000)},
               {kBumpers}}),
         {Code::kScud});
  // The pair one after the other: the second while the first is still held.
  Expect("scud, LB then RB while LB held",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad},
               {Buttons(kLeftShoulder), 0.3, 0.0}, {kBumpers}}),
         {Code::kScud});
  // Up to two seconds between presses.
  Expect("slow but within the gap",
         Play({{kUpPad, 0.1, 1.8}, {kDownPad, 0.1, 1.8}, {kLeftPad, 0.1, 1.8}, {kRightPad, 0.1, 1.8}, {kBumpers}}),
         {Code::kScud});
  Expect("too slow before the last step",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad, 0.1, 2.3}, {kBumpers}}), {});
  Expect("too slow in the middle", Play({{kUpPad}, {kDownPad, 0.1, 2.5}, {kLeftPad}, {kRightPad}, {kBumpers}}), {});
  // A wrong press starts again; a wrong Up is the new first step.
  Expect("wrong direction", Play({{kUpPad}, {kDownPad}, {kRightPad}, {kLeftPad}, {kRightPad}, {kBumpers}}), {});
  Expect("wrong then the whole code",
         Play({{kUpPad}, {kLeftPad}, {kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}), {Code::kScud});
  Expect("a wrong Up restarts at step 1",
         Play({{kUpPad}, {kDownPad}, {kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBothTriggers}}),
         {Code::kDaytona});
  Expect("Up twice then the rest", Play({{kUpPad}, {kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}),
         {Code::kScud});
  Expect("X in the middle", Play({{kUpPad}, {kDownPad}, {Buttons(kX)}, {kLeftPad}, {kRightPad}, {kBumpers}}), {});
  Expect("A before the pair", Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {Buttons(kA)}, {kBumpers}}), {});
  Expect("bumpers before the directions are done", Play({{kUpPad}, {kDownPad}, {kBumpers}, {kLeftPad}, {kRightPad}}),
         {});
  Expect("a bumper with a trigger",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {Input{kLeftShoulder, 0, 255, 0, 0}}}), {});
  Expect("a d-pad diagonal is wrong",
         Play({{kUpPad}, {Buttons(kDpadDown | kDpadLeft)}, {kLeftPad}, {kRightPad}, {kBumpers}}), {});
  // Held buttons: a hold is one press; what is held when reading starts is not a press.
  Expect("a long hold is one press",
         Play({{kUpPad, 1.5}, {kDownPad, 1.0}, {kLeftPad, 0.5}, {kRightPad, 0.5}, {kBumpers, 1.0}}), {Code::kScud});
  {
    Reader r;
    r.Feed(0.0, kUpPad);  // held at the first frame read
    r.Feed(0.1, kUpPad);
    r.Feed(0.2, Input{});
    Expect("Up held from the first frame read is not a press",
           Play({{kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}, &r), {});
    Reader r2;
    r2.Feed(0.0, kUpPad);
    Expect("released after the first frame, the code works",
           Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}, &r2), {Code::kScud});
  }
  Expect("holding Up while pressing Down",
         Play({{kUpPad, 0.3, 0.0}, {Buttons(kDpadUp | kDpadDown), 0.1}, {kLeftPad}, {kRightPad}, {kBumpers}}),
         {Code::kScud});
  Expect("the pair held again does not repeat the code",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers, 0.5, 0.1}, {kBumpers}}), {Code::kScud});
  Expect("two codes in a row",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}, {kUpPad}, {kDownPad}, {kLeftPad},
               {kRightPad}, {kBothTriggers}}),
         {Code::kScud, Code::kDaytona});
  // Triggers: half way presses, a light touch does not.
  Expect("triggers pressed half way",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {Triggers(140, 140)}}), {Code::kDaytona});
  Expect("triggers touched lightly",
         Play({{kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {Triggers(90, 90)}}), {});
  Expect("a stick resting near centre is no press",
         Play({{Stick(0, 12000)}, {kUpPad}, {kDownPad}, {kLeftPad}, {kRightPad}, {kBumpers}}), {Code::kScud});

  std::printf(g_failed ? "%d case(s) FAILED\n" : "all cases passed\n", g_failed);
  return g_failed ? 1 : 0;
}
