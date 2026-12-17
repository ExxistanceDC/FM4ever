// The keyboard's prompt pictures and words in the game (see key_prompt_art.h).
#include "app/key_prompt_art.h"

#include <array>
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>

#include <SDL3/SDL.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/sdl_virtual_key.h>

#include "app/binding_pictures.h"
#include "app/game_font.h"
#include "app/keyboard_input.h"
#include "exec/overlay_font.h"
#include "exec/wide_art.h"
#include "game/controller_layout.h"
#include "gpu/wide_art.h"

REXCVAR_DECLARE(int32_t, fm4_keyboard_layout);  // app\keyboard_input.cpp

namespace fm4::key_prompt_art {
namespace {

namespace kp = fm4::keyboard_pad;
namespace pr = fm4::key_prompts;

std::atomic<uint64_t> g_bindings_changes{0}, g_layout_changes{0}, g_label_changes{0};
std::atomic<uint64_t> g_generation{0};
std::atomic<bool> g_watching{false};

std::mutex g_mutex;  // everything below
bool g_loaded = false, g_ready = false;
key_caps::Library g_library;
pr::Generation g_composed;
bool g_have_pictures = false;
std::array<std::array<key_caps::Image, pr::kPictureCount>, pr::kSetCount> g_pictures;
std::array<char32_t, 256> g_labels{};  // the keyboard's layout's character per key (0: the US one)
// The race keys' pictures: on once the renderer's art is loaded (RefreshBindingArt), what was
// last handed to the renderer, and what shows.
bool g_art_on = false;
pr::Generation g_art_composed;
std::array<key_caps::Image, 2> g_list_handed;
key_caps::Image g_card_handed;
std::atomic<bool> g_list_shown[2] = {false, false};
std::atomic<bool> g_card_shown{false};
std::atomic<int> g_card_layout{-1};
#if FM4EVER_DEV_TOOLS
const kp::BindingSet* g_test_bindings = nullptr;
const kp::RaceLayout* g_test_race = nullptr;
std::atomic<uint64_t> g_test_changes{0};
#endif

// The cap library from the art folder, once (under g_mutex).
void LoadLibraryLocked() {
  if (g_loaded) return;
  g_loaded = true;
  const std::filesystem::path dir = gpu::ArtFolder();
  if (dir.empty()) return;
  key_caps::Image atlas;
  if (!gpu::LoadArtImage(std::filesystem::path("prompts") / "keycaps" / "keycaps.png", &atlas.width, &atlas.height,
                         &atlas.rgba)) {
    REXLOG_WARN("[key prompts] no cap library in the art folder: the keyboard's prompts are the game's own pictures");
    return;
  }
  std::ifstream file(dir / "prompts" / "keycaps" / "keycaps.txt", std::ios::binary);
  std::stringstream index;
  index << file.rdbuf();
  g_ready = g_library.Load(atlas, index.str());
  if (g_ready) {
    REXLOG_INFO("[key prompts] cap library: {} pictures; the keyboard's prompts follow the key bindings",
                g_library.size());
  } else {
    REXLOG_WARN("[key prompts] the cap library could not be read: the keyboard's prompts are the game's own pictures");
  }
}

// SDL's keyboard layout: the character each character key prints, unshifted, as a capital; 0 when it prints none,
// or one Inter cannot draw (the US character then).
char32_t Capital(char32_t c) {
  if (c >= U'a' && c <= U'z') return c - 32;
  if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;  // Latin-1's small letters
  if (c >= 0x100 && c <= 0x17F && (c & 1)) return c - 1;   // Latin Extended-A's pairs (most)
  if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;  // Greek
  if (c >= 0x430 && c <= 0x44F) return c - 32;  // Cyrillic
  if (c >= 0x450 && c <= 0x45F) return c - 80;
  return c;
}

void ReadLabelsLocked() {
  g_labels.fill(0);
  std::array<int, 256> scancode;
  scancode.fill(-1);
  for (int s = 0; s < SDL_SCANCODE_COUNT; ++s) {
    const uint32_t vk = uint32_t(rex::ui::TranslateSDLScancode(SDL_Scancode(s)));
    if (vk && vk < 256 && scancode[vk] < 0) scancode[vk] = s;
  }
  size_t moved = 0;
  for (int vk = 0; vk < 256; ++vk) {
    if (!pr::IsCharacterKey(uint8_t(vk)) || scancode[size_t(vk)] < 0) continue;
    const SDL_Keycode code = SDL_GetKeyFromScancode(SDL_Scancode(scancode[size_t(vk)]), SDL_KMOD_NONE, true);
    if (code == SDLK_UNKNOWN || (code & SDLK_SCANCODE_MASK) || code < 0x21 || code == 0x7F) continue;
    const char32_t c = Capital(char32_t(code));
    const char32_t us = pr::UsCharacter(uint8_t(vk));
    if (c == us || (us == U'-' && c == U'-')) continue;
    if (!renderer::exec::InterHas(std::u32string_view(&c, 1))) continue;
    g_labels[size_t(vk)] = c;
    ++moved;
  }
  if (moved) REXLOG_INFO("[key prompts] the keyboard's layout prints {} key(s) differently from the US layout", moved);
}

pr::CharLabels LabelsLocked() {
  return [](uint8_t key) { return g_labels[key]; };
}

bool SDLCALL WatchKeymap(void*, SDL_Event* event) {
  if (event && event->type == SDL_EVENT_KEYMAP_CHANGED) g_label_changes.fetch_add(1);
  return true;
}

void Watch() {
  if (g_watching.load(std::memory_order_relaxed) || !SDL_WasInit(SDL_INIT_VIDEO)) return;
  if (g_watching.exchange(true)) return;
  SDL_AddEventWatch(WatchKeymap, nullptr);
  g_label_changes.fetch_add(1);  // the layout as SDL now knows it
}

pr::Stamp StampNow() {
  pr::Stamp s;
  s.bindings = g_bindings_changes.load() * 2 + (REXCVAR_GET(fm4_keyboard_layout) == 1 ? 1 : 0);
  s.race_layout = g_layout_changes.load();
  s.labels = g_label_changes.load();
#if FM4EVER_DEV_TOOLS
  s.bindings += g_test_changes.load() << 32;
#endif
  return s;
}

// The sources in force; `keep` holds what they point at while they are used.
struct Held {
  std::shared_ptr<const kp::BindingSet> bindings;
  std::shared_ptr<const kp::RaceLayout> race;
  pr::Sources sources;
};
Held SourcesNow() {
  Held h;
  h.bindings = keyboard_input::CurrentBindings();
  h.race = controller_layout::RaceLayoutFor(0);
  h.sources.bindings = h.bindings.get();
  h.sources.race_layout = h.race.get();
#if FM4EVER_DEV_TOOLS
  if (g_test_bindings) h.sources.bindings = g_test_bindings;
  if (g_test_race) h.sources.race_layout = g_test_race;
#endif
  h.sources.layout = REXCVAR_GET(fm4_keyboard_layout) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
  return h;
}

// Composes every set's pictures when the sources changed; the changed ones to the renderer (under g_mutex).
// The words follow the keys with or without the library; the pictures need it.
void ComposePromptsLocked() {
  const pr::Stamp stamp = StampNow();
  if (!g_composed.Update(stamp)) return;
  // The keyboard's layout once SDL has its keyboard (the US one before).
  if (g_watching.load()) {
    ReadLabelsLocked();
  } else {
    g_labels.fill(0);
  }
  g_generation.fetch_add(1);
  if (!g_ready) return;
  const Held held = SourcesNow();
  const pr::CharLabels labels = LabelsLocked();
  size_t replaced = 0, drawn = 0;
  for (size_t set = 0; set < pr::kSetCount; ++set) {
    const std::array<pr::Recipe, pr::kPictureCount> recipes = pr::RecipesOf(pr::Set(set), held.sources);
    for (size_t p = 0; p < pr::kPictureCount; ++p) {
      bool whole = true;
      key_caps::Image image = key_caps::Draw(g_library, recipes[p], labels, &whole);
      drawn += !whole;
      key_caps::Image& last = g_pictures[set][p];
      const bool changed = !g_have_pictures || image.width != last.width || image.height != last.height ||
                           image.rgba != last.rgba;
      if (!changed) continue;
      const uint32_t style = uint32_t(4 + set);
      const char* file = pr::PictureFile(pr::Picture(p));
      if (pr::Picture(p) == pr::Picture::kLongA) {
        gpu::SetPromptWideAspect(style, "a.png", image.height ? float(image.width) / float(image.height) : 0.0f);
      }
      if (g_have_pictures) {
        std::string name;
        bool swap = false;
        if (gpu::KeyboardPromptImage(style, file, &name, &swap)) {
          std::vector<uint8_t> rgba = image.rgba;
          if (swap) {
            for (size_t i = 0; i + 3 < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
          }
          renderer::exec::ReplaceWideArtImage(name, image.width, image.height, std::move(rgba));
          ++replaced;
        }
      }
      last = std::move(image);
    }
  }
  const bool first = !g_have_pictures;
  g_have_pictures = true;
  if (first) {
    REXLOG_INFO("[key prompts] the keyboard's prompts composed ({} picture(s) drawn in Inter, the rest from the "
                "library)", drawn);
  } else {
    REXLOG_INFO("[key prompts] the keys changed: {} prompt picture(s) replaced ({} drawn in Inter)", replaced, drawn);
  }
}

// The picture `name` to the renderer when it differs from the one handed before.
bool HandOver(const char* name, key_caps::Image&& image, key_caps::Image* handed) {
  if (image.width == handed->width && image.height == handed->height && image.rgba == handed->rgba) return false;
  renderer::exec::ReplaceWideArtImage(name, image.width, image.height, image.rgba);
  *handed = std::move(image);
  return true;
}

// The race keys' pictures: drawn again when the bindings (or the KEYBOARD LAYOUT row) or the
// keyboard's layout changed - not the CONTROLLER layout, which the rows do not depend on (stage 3b) - each about
// 35 ms, only while the keys are rebound (under g_mutex, after ComposePromptsLocked: the keyboard's labels are
// current). `force`: now, whatever the stamp (the renderer's art just loaded).
void RefreshArtLocked(bool force) {
  if (!g_art_on) return;
  pr::Stamp stamp = StampNow();
  stamp.race_layout = 0;
  if (!g_art_composed.Update(stamp) && !force) return;
  const Held held = SourcesNow();
  const kp::BindingSet& bindings = *held.sources.bindings;
  const pr::CharLabels labels = LabelsLocked();
  const binding_pictures::CapSource cap = [&labels](uint8_t key) {
    return g_ready ? key_caps::KeyCap(g_library, key, true, labels) : key_caps::Image{};
  };
  if (gpu::KbmList()) {
    const game_font::Font* font = game_font::Get(game_font::Face::kA);
    for (int layout = 0; layout < 2; ++layout) {
      const kp::Layout l = layout ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
      bool shown = false, replaced = false;
      if (binding_pictures::ShowsList(bindings, l)) {
        key_caps::Image image;
        if (g_ready && binding_pictures::DrawList(binding_pictures::RaceList(bindings, l), font, cap,
                                                  gpu::KbmListLook(), &image)) {
          replaced = HandOver(gpu::KbmListName(layout), std::move(image), &g_list_handed[size_t(layout)]);
          shown = true;
        } else {
          REXLOG_WARN("[key prompts] the KEYBOARD + MOUSE page's race list ({}) cannot be drawn (the cap library or "
                      "FM4's font missing): the keyboard picture stays", layout ? "no numpad" : "numpad");
        }
      }
      if (shown != g_list_shown[layout].exchange(shown) || replaced) {
        REXLOG_INFO("[key prompts] KEYBOARD + MOUSE ({}): {}", layout ? "no numpad" : "numpad",
                    shown ? "the race list in the picture's place (keys rebound)" : "the keyboard picture");
      }
    }
  }
  if (gpu::HowToPlayCard()) {
    const int layout = held.sources.layout == kp::Layout::kNoNumpad ? 1 : 0;
    bool shown = false, replaced = false;
    if (binding_pictures::ShowsList(bindings, held.sources.layout)) {
      key_caps::Image image;
      if (g_ready && binding_pictures::DrawCard(binding_pictures::Card(bindings, held.sources.layout),
                                                game_font::Get(game_font::Face::kA), cap, &image)) {
        replaced = HandOver(gpu::HowToPlayCardName(), std::move(image), &g_card_handed);
        shown = true;
      } else {
        REXLOG_WARN("[key prompts] HOW TO PLAY's key card cannot be drawn (the cap library missing): the keyboard "
                    "picture stays");
      }
    }
    const bool was = g_card_shown.exchange(shown);
    const int was_layout = g_card_layout.exchange(layout);
    if (was != shown || was_layout != layout || replaced) {
      REXLOG_INFO("[key prompts] HOW TO PLAY ({}): {}", layout ? "no numpad" : "numpad",
                  shown ? "the six-key card (keys rebound)" : "the keyboard picture");
    }
  }
}

void RefreshLocked() {
  LoadLibraryLocked();
  ComposePromptsLocked();
  RefreshArtLocked(false);
}

bool Stale() {
  // The fast check without the lock: the counters against the last composition's.
  static std::atomic<uint64_t> seen{~0ull};
  const pr::Stamp s = StampNow();
  const uint64_t sum = s.bindings * 1000003ull + s.race_layout * 7919ull + s.labels;
  return seen.exchange(sum) != sum;
}

}  // namespace

bool Ready() {
  std::lock_guard lock(g_mutex);
  LoadLibraryLocked();
  return g_ready;
}

bool Picture(pr::Set set, pr::Picture picture, key_caps::Image* out) {
  std::lock_guard lock(g_mutex);
  RefreshLocked();
  if (!g_ready || !g_have_pictures) return false;
  *out = g_pictures[size_t(set)][size_t(picture)];
  return out->width > 0;
}

uint64_t Generation() {
  Watch();
  if (Stale()) {
    std::lock_guard lock(g_mutex);
    RefreshLocked();
  }
  return g_generation.load();
}

void NoteBindingsChanged() {
  g_bindings_changes.fetch_add(1);
  Generation();
}

void NoteLayoutChanged() {
  g_layout_changes.fetch_add(1);
  Generation();
}

std::string Words(std::string_view text, pr::Set set, bool* complete) {
  std::lock_guard lock(g_mutex);
  RefreshLocked();
  const Held held = SourcesNow();
  return pr::FillWords(text, set, held.sources, LabelsLocked(), complete);
}

bool KeyCap(uint8_t key, bool wide, key_caps::Image* out) {
  std::lock_guard lock(g_mutex);
  RefreshLocked();
  if (!g_ready) return false;
  *out = key_caps::KeyCap(g_library, key, wide, LabelsLocked());
  return out->width > 0;
}

void RefreshBindingArt() {
  std::lock_guard lock(g_mutex);
  g_art_on = true;
  LoadLibraryLocked();
  ComposePromptsLocked();
  RefreshArtLocked(true);
}

bool ListShown(int layout) { return layout >= 0 && layout < 2 && g_list_shown[layout].load(); }

bool CardShown(int layout) { return g_card_shown.load() && g_card_layout.load() == layout; }

#if FM4EVER_DEV_TOOLS
void SetTestSources(const kp::BindingSet* bindings, const kp::RaceLayout* race_layout) {
  {
    std::lock_guard lock(g_mutex);
    g_test_bindings = bindings;
    g_test_race = race_layout;
    g_test_changes.fetch_add(1);
  }
  Generation();
}
#endif

}  // namespace fm4::key_prompt_art
