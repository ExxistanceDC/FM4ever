// Frame sequences: frames.tsv lines round-trip, and sequence.txt parses.
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "ir/frame_sequence.h"

using namespace renderer::ir;

TEST_CASE("a sequence frame line round-trips", "[sequence]") {
  SequenceFrame f;
  f.frame = 2203;
  f.aspect = 1.34375f;
  f.hud_area = 100.0f;
  f.menu_scene = false;
  f.side_visibility = 1.0f;
  f.cut = true;
  f.present_interval = 2;
  f.frame_steps = 3;
  f.swap_interval_ms = 33.3125;
  f.frontbuffer_address = 0x1FA00000;
  f.frontbuffer_length = 0x384000;
  f.frontbuffer_version = 123456789;
  f.overlay = {"120 FPS", "GPU 26.1 MS|CPU 12"};  // a '|' inside a line becomes a space
  f.occlusion = {{12, 0x1BCD0020}, {13, 0x1BCD0000}};
  const std::string line = FormatSequenceFrame(f);
  SequenceFrame back;
  REQUIRE(ParseSequenceFrame(line, &back));
  CHECK(back.frame == f.frame);
  CHECK(back.aspect == f.aspect);
  CHECK(back.hud_area == f.hud_area);
  CHECK(back.cut);
  CHECK(back.present_interval == 2);
  CHECK(back.frame_steps == 3);
  CHECK(back.swap_interval_ms == f.swap_interval_ms);
  CHECK(back.frontbuffer_address == f.frontbuffer_address);
  CHECK(back.frontbuffer_length == f.frontbuffer_length);
  CHECK(back.frontbuffer_version == f.frontbuffer_version);
  REQUIRE(back.overlay.size() == 2);
  CHECK(back.overlay[0] == "120 FPS");
  CHECK(back.overlay[1] == "GPU 26.1 MS CPU 12");
  CHECK(back.occlusion == f.occlusion);
  // The header has as many columns; a damaged line is refused.
  SequenceFrame none;
  CHECK_FALSE(ParseSequenceFrame(SequenceFramesHeader(), &none));
  CHECK_FALSE(ParseSequenceFrame(line.substr(0, line.size() / 2), &none));
}

TEST_CASE("a line recorded with motion interpolation still reads", "[sequence]") {
  // frames.tsv of a sequence recorded earlier: the "interpolation" column (the ninth) 1.
  const std::string line =
      "2485\t1.34375\t100\t0\t1\t0\t2\t2\t1\t33.3125\t1FA00000:384000\t42\t30 FPS\t12:1BCD0020";
  SequenceFrame back;
  REQUIRE(ParseSequenceFrame(line, &back));
  CHECK(back.frame == 2485);
  CHECK(back.present_interval == 2);
  CHECK(back.frontbuffer_version == 42);
  CHECK(back.occlusion.size() == 1);
}

TEST_CASE("an empty overlay and no occlusion events", "[sequence]") {
  SequenceFrame f;
  f.frame = 1;
  SequenceFrame back;
  REQUIRE(ParseSequenceFrame(FormatSequenceFrame(f) + "\r\n", &back));
  CHECK(back.overlay.empty());
  CHECK(back.occlusion.empty());
}

TEST_CASE("sequence.txt", "[sequence]") {
  const auto v = ParseSequenceInfo("# a comment\nscene=single\r\nscale=2\nscale=3\nnot a pair\n");
  CHECK(v.at("scene") == "single");
  CHECK(v.at("scale") == "3");
  CHECK(v.size() == 2);
}
