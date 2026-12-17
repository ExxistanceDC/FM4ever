// The keyboard's prompt pictures and words in the game: app\key_prompts.h's composer fed with the
// bindings in force (keyboard_input), the CONTROLLER page's layout (game\controller_layout.h) and the
// keyboard's own layout (SDL: the letters the keys print), drawn with app\key_caps.h's cap library,
// and handed to the renderer (exec\wide_art.h ReplaceWideArtImage) whenever one of the three changes.
// The help bars' long key (game\prompt_keys.cpp), the game's sentences (game\prompt_strings.cpp),
// FM4ever's own pages (app\pad_glyphs.h) and the KEY BINDINGS screen (app\keybind_dialog.cpp) read it.
//
// Without the cap library in the art folder nothing here draws: the keyboard's prompts are then the game's own button
// pictures (the fixed sets are retired), FM4ever's pages draw their plain button shapes.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "app/key_caps.h"
#include "app/key_prompts.h"

namespace fm4::key_prompt_art {

// The cap library was read (once, on the first ask; from the art folder's prompts\keycaps\).
bool Ready();

// A picture of a set as it is now (natural colours). False without the library.
bool Picture(key_prompts::Set set, key_prompts::Picture picture, key_caps::Image* out);

// Composes again when the bindings, the CONTROLLER page's layout or the keyboard's layout changed since the last time,
// and replaces the renderer's pictures that changed; then the generation, which moves on with every change of what the
// pictures or the words show. Cheap when nothing changed. Any thread.
uint64_t Generation();

// The changes (they compose again at once, or at the next Generation()).
void NoteBindingsChanged();  // keyboard_input::ReloadBindings
void NoteLayoutChanged();    // controller_layout: a guest user 0 layout published

// A sentence's keys in a set's words (key_prompts::FillWords) as things are now (with or without the cap library);
// `complete` false when a control in it has no key.
std::string Words(std::string_view text, key_prompts::Set set, bool* complete = nullptr);

// A key's cap for FM4ever's own pages: a long key's wide key when `wide`, else its square cap; the keyboard's layout's
// letters. False without the library.
bool KeyCap(uint8_t key, bool wide, key_caps::Image* out);

// The pictures of the race keys (app\binding_pictures.h): the KEYBOARD + MOUSE page's list per
// KEYBOARD LAYOUT and HOW TO PLAY's six-key card, drawn when the keys change (as the prompts) while they are off the
// layout's own, and handed to the renderer by their names (gpu\wide_art.h KbmListName, HowToPlayCardName). Drawn
// only once the renderer's art is loaded (gpu\wide_art.cpp calls RefreshBindingArt then), with the cap library and
// FM4's font.
void RefreshBindingArt();
// The page shows the list of this layout (0 numpad, 1 no numpad) in its picture's place: the keys are off the
// layout's own and the list is drawn. Any thread, cheap.
bool ListShown(int layout);
// HOW TO PLAY shows the card for this layout (as ListShown). Any thread, cheap.
bool CardShown(int layout);

#if FM4EVER_DEV_TOOLS
// Test aid (fm4_debug_prompt_shots): composes for these bindings and this race layout instead of the ones in force
// (null: back to them), as a change would, without saving or reloading anything.
void SetTestSources(const keyboard_pad::BindingSet* bindings, const keyboard_pad::RaceLayout* race_layout);
#endif

}  // namespace fm4::key_prompt_art
