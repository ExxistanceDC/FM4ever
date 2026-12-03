// Development check of the FM4 font reader: draws a text from a *_vector_aa.dt file
// (extracted from the player's media\UI\Fonts.zip, e.g. with scripts\data\fzip.py) as the page draws
// it, into a grey PGM, to compare with the game's own text in a screenshot.
//   fm4_font_check <font.dt> <em pixels> <text> <out.pgm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/game_font.h"

int main(int argc, char** argv) {
  if (argc != 5) {
    std::fprintf(stderr, "usage: fm4_font_check <font.dt> <em pixels> <text> <out.pgm>\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto font = fm4::game_font::Load(bytes);
  if (!font) {
    std::fprintf(stderr, "%s: not a font this reader knows\n", argv[1]);
    return 1;
  }
  const float em = float(std::atof(argv[2]));
  std::u16string text;
  for (const char* c = argv[3]; *c; ++c) text.push_back(char16_t(uint8_t(*c)));
  const float ascent = fm4::game_font::Ascent(font.get()), descent = fm4::game_font::Descent(font.get());
  fm4::game_ui_art::Image image;
  image.width = uint32_t(std::ceil(fm4::game_font::Advance(font.get(), text) * em + em * 0.4f));
  image.height = uint32_t(std::ceil((ascent + descent) * em)) + 4;
  image.rgba.assign(size_t(image.width) * image.height * 4, 0);
  fm4::game_font::Draw(font.get(), text, em, em * 0.2f, std::ceil(ascent * em) + 2.0f, &image);
  std::ofstream out(argv[4], std::ios::binary);
  out << "P5\n" << image.width << " " << image.height << "\n255\n";
  for (size_t i = 0; i < size_t(image.width) * image.height; ++i) out.put(char(image.rgba[i * 4 + 3]));
  std::printf("%zu glyphs, capitals %.3f em; %ux%u -> %s\n", fm4::game_font::GlyphCount(font.get()),
              fm4::game_font::CapHeight(font.get()), image.width, image.height, argv[4]);
  return 0;
}
