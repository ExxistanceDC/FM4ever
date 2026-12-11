// Checks the in-game guide's chord filter and card sizes (app\guide_chord.h, app\guide_layout.h).
// cmake --build out\fm4 --target fm4_guide_test, then out\fm4\fm4_guide_test.exe.
#include <cmath>
#include <cstdio>
#include <utility>

#include "app/custom_music.h"
#include "app/guide_chord.h"
#include "app/guide_layout.h"
#include "app/input_gate.h"
#include "game/guide_walk.h"

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failed;
  }
}

using fm4::guide_chord::Filter;
using fm4::guide_chord::kBack;
using fm4::guide_chord::kStart;
constexpr uint16_t kA = 0x1000;

// Feeds `buttons` from t0 to t1 in 8 ms reads; returns what the game read at the last, counts the fires.
uint16_t Run(Filter& f, uint16_t buttons, int64_t t0, int64_t t1, int* fires, bool* ever_shown = nullptr,
             uint16_t watch = 0) {
  uint16_t out = 0;
  for (int64_t t = t0; t <= t1; t += 8) {
    bool fired = false;
    out = f.Apply(buttons, t, &fired);
    if (fired) ++*fires;
    if (ever_shown && (out & watch)) *ever_shown = true;
  }
  return out;
}

void ChordTests() {
  {
    // BACK, then START 40 ms later: the chord; neither reaches the game, until let go and pressed again.
    Filter f;
    int fires = 0;
    bool shown = false;
    Run(f, kBack, 0, 40, &fires, &shown, kBack | kStart);
    Run(f, kBack | kStart, 48, 300, &fires, &shown, kBack | kStart);
    Check(fires == 1, "chord BACK then START fires once");
    Check(!shown, "chord: neither button reaches the game");
    Run(f, 0, 308, 400, &fires);
    bool fired = false;
    Check(f.Apply(kStart, 408, &fired) == 0 && !fired, "START after the chord is held back again");
  }
  {
    // START then BACK within the time.
    Filter f;
    int fires = 0;
    Run(f, kStart, 0, 90, &fires);
    Run(f, kStart | kBack, 96, 120, &fires);
    Check(fires == 1, "chord START then BACK fires");
  }
  {
    // Both in the same read.
    Filter f;
    bool fired = false;
    Check(f.Apply(kStart | kBack, 0, &fired) == 0 && fired, "chord in one read");
  }
  {
    // START held alone: hidden for kHoldMs, then shown as held.
    Filter f;
    bool fired = false;
    Check(f.Apply(kStart, 0, &fired) == 0, "START held back at first");
    Check(f.Apply(kStart, 50, &fired) == 0, "START still held back at 50 ms");
    Check(f.Apply(kStart, fm4::guide_chord::kHoldMs - 8, &fired) == 0, "START still held back before kHoldMs");
    Check(f.Apply(kStart, fm4::guide_chord::kHoldMs + 4, &fired) == kStart, "START passed on after kHoldMs");
    Check(f.Apply(kStart, fm4::guide_chord::kHoldMs + 100, &fired) == kStart && !fired, "START stays as it is");
  }
  {
    // The player's chord on the mode select: BACK, then START 180 ms later. The chord; BACK never
    // reaches the game, so the mode select's OPTIONS (BACK) does not open.
    Filter f;
    int fires = 0;
    bool shown = false;
    Run(f, kBack, 0, 176, &fires, &shown, kBack | kStart);
    Run(f, kBack | kStart, 184, 500, &fires, &shown, kBack | kStart);
    Run(f, kStart, 508, 600, &fires, &shown, kBack | kStart);  // BACK let go first, START still held
    Check(fires == 1, "BACK then START 180 ms apart: the chord");
    Check(!shown, "BACK then START 180 ms apart: neither reaches the game");
  }
  {
    // A lone BACK tap of 120 ms (a normal press): reaches the game as it is let go, no chord.
    Filter f;
    int fires = 0;
    bool shown = false;
    Run(f, kBack, 0, 120, &fires, &shown, kBack);
    Check(!shown, "a 120 ms BACK is held back while down");
    bool fired = false;
    Check(f.Apply(0, 128, &fired) == kBack && !fired, "a 120 ms BACK reaches the game as it is let go");
    Check(fires == 0, "a lone BACK is no chord");
  }
  {
    // A lone BACK held: reaches the game at kHoldMs and stays.
    Filter f;
    int fires = 0;
    Check(Run(f, kBack, 0, fm4::guide_chord::kHoldMs - 8, &fires) == 0, "a held BACK is held back until kHoldMs");
    Check(Run(f, kBack, fm4::guide_chord::kHoldMs, fm4::guide_chord::kHoldMs + 200, &fires) == kBack,
          "a held BACK reaches the game after kHoldMs");
  }
  {
    // A short BACK tap (30 ms): reaches the game late, as a press kTapMs long, then released.
    Filter f;
    int fires = 0;
    Run(f, kBack, 0, 24, &fires);
    bool fired = false;
    Check(f.Apply(0, 32, &fired) == kBack, "a tap let go reaches the game");
    Check(f.Apply(0, 32 + fm4::guide_chord::kTapMs - 8, &fired) == kBack, "the tap lasts kTapMs");
    Check(f.Apply(0, 32 + fm4::guide_chord::kTapMs + 8, &fired) == 0, "then it is let go");
    Check(fires == 0, "a tap is no chord");
  }
  {
    // START too late after BACK: both reach the game, no chord.
    Filter f;
    int fires = 0;
    Run(f, kBack, 0, fm4::guide_chord::kHoldMs + 4, &fires);
    bool fired = false;
    Check(f.Apply(kBack | kStart, fm4::guide_chord::kHoldMs + 60, &fired) == (kBack | kStart) && !fired,
          "a late second button is no chord");
  }
  {
    // Other buttons pass untouched; START pressed while BACK is already held (passed on): no hold, no chord.
    Filter f;
    bool fired = false;
    Check(f.Apply(kA, 0, &fired) == kA, "A passes");
    int fires = 0;
    Run(f, kBack, 8, fm4::guide_chord::kHoldMs + 100, &fires);
    Check(f.Apply(kBack | kStart, fm4::guide_chord::kHoldMs + 108, &fired) == (kBack | kStart) && !fired,
          "START with BACK long held passes");
  }
}

// The walk's settling (game\guide_walk.h):, a step from a passing screen.
void WalkTests() {
  using fm4::guide_walk::kGapMs;
  using fm4::guide_walk::kSettleMs;
  using fm4::guide_walk::Steady;
  Steady s;
  Check(!s.For(0), "no screen: not settled");
  for (int64_t t = 0; t <= 400; t += 16) s.Seen(0x2E340D90, t);
  Check(!s.For(400), "a screen 400 ms in: not settled");
  // The game puts its post-race menu over it: a new run starts.
  for (int64_t t = 416; t <= 416 + kSettleMs - 32; t += 16) s.Seen(0x2E0C3AE0, t);
  Check(!s.For(416 + kSettleMs - 32), "another screen took over: its own time counts");
  for (int64_t t = 416 + kSettleMs - 16; t <= 416 + kSettleMs + 16; t += 16) s.Seen(0x2E0C3AE0, t);
  Check(s.For(416 + kSettleMs + 16), "the post-race menu settled");
  // Its input stops (a loading screen): no longer settled, and a later run on it starts over.
  Check(!s.For(416 + kSettleMs + 16 + kGapMs), "input gone: not settled");
  s.Seen(0x2E0C3AE0, 5000);
  Check(!s.For(5000), "back after a gap: starts over");
  s.Reset();
  Check(!s.For(5000) && s.screen() == 0, "reset");

  // The black cover.
  using fm4::guide_walk::Cover;
  const auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
  {
    Cover c;
    Check(c.Alpha(1000) == 0.0f && c.Done(1000) && !c.Quiet(1000), "cover: nothing before a walk");
    c.Start(1000);
    Check(near(c.Alpha(1000 + Cover::kFadeMs / 2), 0.5f), "cover: half way through the fade out");
    Check(!c.Black(1000 + Cover::kFadeMs / 2), "cover: not black while fading");
    Check(c.Black(1000 + Cover::kFadeMs) && c.Quiet(1000 + Cover::kFadeMs), "cover: black, quiet");
    Check(c.Alpha(20000) == 1.0f && !c.Done(20000), "cover: stays black while the walk runs");
    c.Finish(20000);
    Check(!c.Quiet(20000), "cover: the target's sounds are heard");
    Check(near(c.Alpha(20000 + Cover::kFadeMs / 2), 0.5f), "cover: half way through the fade in");
    Check(c.Alpha(20000 + Cover::kFadeMs) == 0.0f && c.Done(20000 + Cover::kFadeMs), "cover: gone");
    c.Finish(30000);
    Check(c.Alpha(30000) == 0.0f, "cover: a second finish changes nothing");
  }
  {
    // The walk never says it is done: the cover fades in by itself at kMaxMs.
    Cover c;
    c.Start(0);
    Check(c.Alpha(Cover::kMaxMs - 1) == 1.0f, "cover timeout: black up to kMaxMs");
    Check(!c.Quiet(Cover::kMaxMs) && !c.Black(Cover::kMaxMs), "cover timeout: no longer quiet");
    Check(c.Alpha(Cover::kMaxMs + Cover::kFadeMs) == 0.0f && c.Done(Cover::kMaxMs + Cover::kFadeMs),
          "cover timeout: faded back in");
  }
  {
    // Finished while still fading out: fades back from where it got to.
    Cover c;
    c.Start(0);
    c.Finish(Cover::kFadeMs / 2);
    Check(near(c.Alpha(Cover::kFadeMs / 2), 0.5f), "cover early finish: from half");
    Check(c.Alpha(Cover::kFadeMs) == 0.0f, "cover early finish: back in after half a fade");
    // A new walk while fading in starts from the current alpha.
    Cover d;
    d.Start(0);
    d.Finish(Cover::kFadeMs);
    d.Start(Cover::kFadeMs + Cover::kFadeMs / 2);
    Check(near(d.Alpha(Cover::kFadeMs + Cover::kFadeMs / 2), 0.5f), "cover restart: from the current alpha");
  }
}

void GateTests() {
  using fm4::host_input::PadState;
  using fm4::input_gate::Gate;
  constexpr uint16_t kY = 0x8000, kB = 0x2000, kAButton = 0x1000;
  Gate gate;
  PadState pad;
  pad.buttons = kY;
  pad.left_x = 20000;
  pad.right_trigger = 200;
  Check(gate.Filter(pad).buttons == kY && gate.Filter(pad).left_x == 20000, "open: the game-side reads pass");
  gate.Block();
  const PadState blocked = gate.Filter(pad);
  Check(blocked.buttons == 0 && blocked.left_x == 0 && blocked.right_trigger == 0 && blocked.left_trigger == 0,
        "a page up: buttons, sticks and triggers read idle");
  gate.Block();  // nested
  PadState held;
  held.buttons = kB;
  held.right_trigger = 200;
  gate.Unblock(held);
  Check(gate.blocked() && gate.Filter(pad).buttons == 0, "nested blocks: still idle after one unblock");
  gate.Unblock(held);  // the page closed with B and RT held
  PadState now;
  now.buttons = kB | kAButton;
  now.right_trigger = 200;
  now.right_x = -9000;
  PadState out = gate.Filter(now);
  Check(out.buttons == kAButton && out.right_trigger == 0 && out.right_x == -9000,
        "after the close: held B and RT hidden, a new A and the stick pass");
  now.buttons = 0;
  now.right_trigger = 10;
  gate.Filter(now);  // let go
  now.buttons = kB;
  now.right_trigger = 200;
  out = gate.Filter(now);
  Check(out.buttons == kB && out.right_trigger == 200, "pressed again after letting go: seen");

  // The Extreme Camera hides the controller from the game alone: it still reads its sticks and Y / B
  // through the gate; a page over it idles them; the Y that ends it is hidden until let go.
  Gate cam;
  cam.HideGame();
  PadState fly;
  fly.left_x = 20000;
  fly.right_y = -15000;
  fly.right_trigger = 200;
  out = cam.Filter(fly);
  Check(!cam.blocked() && out.left_x == 20000 && out.right_y == -15000 && out.right_trigger == 200,
        "the game hidden: the camera still reads its sticks and triggers");
  fly.buttons = kY;
  Check(cam.Filter(fly).buttons == kY, "the game hidden: the camera still reads Y");
  cam.Block();  // the guide opened over the camera
  Check(cam.Filter(fly).buttons == 0 && cam.Filter(fly).left_x == 0, "a page over the camera: it reads idle");
  PadState closing;
  closing.buttons = kB;
  cam.Unblock(closing);
  fly.buttons = kB;
  Check(cam.Filter(fly).buttons == 0 && cam.Filter(fly).left_x == 20000,
        "the page closed with B: B hidden from the camera, the sticks back");
  fly.buttons = 0;
  cam.Filter(fly);
  PadState ending;
  ending.buttons = kY;
  cam.HideGame();  // nested
  cam.ShowGame(ending);
  Check(cam.game_hidden(), "nested hides: still hidden after one show");
  cam.ShowGame(ending);  // the camera ended with Y held
  Check(!cam.game_hidden() && cam.Filter(ending).buttons == 0, "after the camera: its Y hidden until let go");
  cam.Filter(PadState{});
  Check(cam.Filter(ending).buttons == kY, "Y pressed again after letting go: seen");
}

void LayoutTests() {
  using namespace fm4::guide_layout;
  auto near = [](float a, float b) { return std::fabs(a - b) < 1.0f; };
  // 1920 x 1080: frame 1.5, zoom 1, the card 960 x 639.
  float s = Scale(FrameScale(1920, 1080));
  Check(near(kCardW * s, 960) && near(kCardH * s, 639), "1080p card 960 x 639");
  // 3440 x 1440: frame 2, the card 1280 x 852 (the same 16:9 size on 21:9).
  s = Scale(FrameScale(3440, 1440));
  Check(near(kCardW * s, 1280) && near(kCardH * s, 852), "21:9 card 1280 x 852");
  // The Deck, 1280 x 800: frame 1, zoom 1.30, the card 835 x 556.
  s = Scale(FrameScale(1280, 800));
  Check(std::fabs(Zoom(FrameScale(1280, 800)) - 1.304f) < 0.01f, "Deck zoom 1.30");
  Check(near(kCardW * s, 835) && near(kCardH * s, 556), "Deck card 835 x 556");
  Check(kRowCap * s >= kMinRowPx - 0.01f, "Deck row capitals at least 15 px");
  // 4K: zoom 1.
  Check(Zoom(FrameScale(3840, 2160)) == 1.0f, "4K zoom 1");
  // The button bar at FM4's own size fits under its rule inside the card (zoom 1 is the tightest: on a grown card
  // the bar's frame-sized pictures take fewer card units), with room left at the card's foot.
  Check(kBarRule + kThinToBall + kPromptBall <= kCardH - 4.0f, "the button bar fits the card");
  Check(kBarRule > kBottom, "the button bar's rule is under the panels");
  // FM4's bar measured at frame scale 3 (4306 x 2160): balls 67 px, label capitals 27 px.
  Check(std::fabs(kPromptBall * 3.0f - 67.0f) < 2.0f && std::fabs(kPromptCap * 3.0f - 27.0f) < 1.0f,
        "prompt sizes match FM4's bar");
  // The gap between LT and RT: 2 px on the player's 4306 x 2160 window, at least 1 px at 1080p and on the Deck.
  Check(PairGapPx(FrameScale(4306, 2160)) == 2.0f, "pair gap 2 px at 4306 x 2160");
  Check(PairGapPx(FrameScale(1920, 1080)) == 1.0f && PairGapPx(FrameScale(1280, 800)) == 1.0f,
        "pair gap 1 px at 1080p and on the Deck");
  Check(PairGapPx(FrameScale(3840, 2160)) == 2.0f, "pair gap 2 px at 4K");
  // The volume bars' segments: whole pixels, the bar within 5 px of its width, at the player's 4306 x 2160
  // window, 1080p, 1440p and the Deck.
  for (const float s : {Scale(FrameScale(4306, 2160)), Scale(FrameScale(1920, 1080)), Scale(FrameScale(3440, 1440)),
                        Scale(FrameScale(1280, 800))}) {
    const LevelSegments l = LevelSegmentsAt(s);
    Check(l.segment >= 1.0f && l.gap >= 1.0f && l.segment == std::floor(l.segment) && l.gap == std::floor(l.gap),
          "level segments in whole pixels");
    Check(l.total == 10.0f * l.segment + 9.0f * l.gap && std::fabs(l.total - kLevelW * s) <= 5.0f,
          "level bar within 5 px of its width");
    std::printf("level bar at scale %.3f: segments %.0f px, gaps %.0f px, %.0f px wide (aimed at %.1f)\n", s,
                l.segment, l.gap, l.total, kLevelW * s);
  }
  // The MUSIC page's six buttons: one top, one size, one gap, whole pixels, at the player's window, 1080p,
  // 1440p and the Deck (the card's corner on a whole pixel, as the guide places it); the row inside the PLAYING
  // pane with its 14-unit margin.
  for (const auto& [w, h] : {std::pair{4306.0f, 2160.0f}, std::pair{1920.0f, 1080.0f}, std::pair{3440.0f, 1440.0f},
                             std::pair{1280.0f, 800.0f}}) {
    const float s = Scale(FrameScale(w, h));
    const float ox = std::round(w * 0.5f - kCardW * s * 0.5f), oy = std::round(h * 0.5f - kCardH * s * 0.5f);
    const ButtonRowPx r = MusicButtonsPx(s, ox, oy);
    bool even = r.top == std::floor(r.top) && r.size == std::floor(r.size) && r.gap == std::floor(r.gap);
    for (int i = 0; i < kMusicButtonCount; ++i) {
      even = even && r.left[i] == std::floor(r.left[i]) && (i == 0 || r.left[i] - r.left[i - 1] == r.size + r.gap);
    }
    Check(even, "music buttons: one top, size and gap in whole pixels");
    const float row_right = r.left[kMusicButtonCount - 1] + r.size;
    Check(row_right <= ox + (kPad + kPlayingW - 14.0f) * s + 0.5f && r.left[0] >= ox + (kPad + 14.0f) * s - 0.5f,
          "music buttons: the row fits the PLAYING pane");
    // Centred across the pane: the two margins within a pixel of each other.
    const float margin_left = r.left[0] - (ox + kPad * s), margin_right = ox + (kPad + kPlayingW) * s - row_right;
    Check(std::fabs(margin_left - margin_right) <= 1.0f, "music buttons: centred in the PLAYING pane");
    std::printf("music buttons at %.0f x %.0f: %.0f px buttons, %.0f px gaps, margins %.1f / %.1f px\n", w, h, r.size,
                r.gap, margin_left, margin_right);
  }
  // REPEAT's button steps OFF > TRACK > PLAYLIST > OFF.
  {
    using fm4::custom_music::NextRepeat;
    using fm4::custom_music::Repeat;
    Check(NextRepeat(Repeat::kOff) == Repeat::kTrack && NextRepeat(Repeat::kTrack) == Repeat::kPlaylist &&
              NextRepeat(Repeat::kPlaylist) == Repeat::kOff,
          "REPEAT: OFF > TRACK > PLAYLIST > OFF");
    Check(fm4::custom_music::Status{}.repeat == Repeat::kPlaylist, "REPEAT: PLAYLIST by default");
  }
  // The song list holds kSongRows rows above its foot.
  Check(int((kBottom - 30.0f - (kTop + kSongRowsTop)) / kSongRowH) == kSongRows, "8 song rows");
}

}  // namespace

int main() {
  ChordTests();
  WalkTests();
  GateTests();
  LayoutTests();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
