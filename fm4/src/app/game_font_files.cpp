// FM4's own UI fonts: read from the player's media\UI\Fonts.zip; see game_font.h.
#include <memory>
#include <mutex>
#include <vector>

#include <rex/logging.h>

#include "app/game_font.h"
#include "app/game_ui_art.h"

namespace fm4::game_font {

const Font* Get(Face face) {
  struct Slot {
    std::once_flag once;
    std::unique_ptr<Font, void (*)(Font*)> font{nullptr, [](Font*) {}};
  };
  static Slot slots[3];
  const int index = face == Face::kA ? 0 : face == Face::kB ? 1 : 2;
  Slot& slot = slots[index];
  std::call_once(slot.once, [&slot, index] {
    static constexpr const char* kMembers[] = {"a_vector_aa.dt", "b_vector_aa.dt", "d_vector_aa.dt"};
    const char* member = kMembers[index];
    std::vector<uint8_t> bytes;
    if (!game_ui_art::ReadUiZipMember("Fonts.zip", member, &bytes)) return;
    auto font = Load(bytes);
    if (!font) {
      REXLOG_WARN("[game font] {}: not a font this reader knows", member);
      return;
    }
    REXLOG_INFO("[game font] {}: {} glyphs, capitals {:.3f} em, ascent {:.3f}, descent {:.3f}", member,
                GlyphCount(font.get()), CapHeight(font.get()), Ascent(font.get()), Descent(font.get()));
    slot.font = std::move(font);
  });
  return slot.font.get();
}

}  // namespace fm4::game_font
