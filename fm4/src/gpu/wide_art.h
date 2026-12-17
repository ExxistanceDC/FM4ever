// Wide art: FM4's full-screen pictures that have wider versions, and their loading.
// The images are the player's (PNG, not in git), in fm4_wide_art_dir; the table of originals is
// in wide_art.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "app/binding_pictures.h"
#include "exec/wide_art.h"

namespace fm4::gpu {

// The table's images that exist in fm4_wide_art_dir, decoded (WIC on Windows, stb_image on Linux); missing ones
// are skipped.
std::vector<renderer::exec::WideArtImage> LoadWideArt();

// The shape (width over height) of the wide form of a prompt picture `file` (e.g. "a.png") in the renderer's
// style `style` (pad_style::RendererIndex), as LoadWideArt loaded it; 0 when there is none (the
// keyboard's long keys). Any thread, after LoadWideArt.
float PromptWideAspect(uint32_t style, const char* file);
// The same, set again when the picture changes (the keyboard's long key follows the bindings).
void SetPromptWideAspect(uint32_t style, const char* file, float aspect);

// A prompt picture of the keyboard's sets (app\key_prompt_art.h): the renderer's name of the
// image for `file` ("a.png", "wide/a.png" ...) in the renderer's style `style` (4-7), and whether its pixels are kept
// with red and blue swapped (the 8-bit originals, stored B, G, R, A). False for a file the game has no original of
// (the LB picture, FM4ever's own pages').
bool KeyboardPromptImage(uint32_t style, const char* file, std::string* name, bool* swap_red_blue);

// The art folder (fm4_wide_art_dir, resolved; empty when none).
std::filesystem::path ArtFolder();

// How far the title's car panels' wide images reach, as the renderer's WideArt::TitleReach (their
// width over the originals' at the same height; 0 without any): set by LoadWideArt. The title's
// 2D layout follows from it (the B prompt places itself by it).
float TitlePanelReach();

// Whether HOW TO PLAY's keyboard picture of a layout (0 numpad, 1 no numpad) was loaded
// (game\howto_keyboard.cpp lays the page out for it only then). Set by LoadWideArt.
bool HowToPlayKeyboard(int layout);

// Whether the KEYBOARD + MOUSE page's keyboard pictures (both layouts, their labels drawn
// in) were loaded (game\kbm_keyboard.cpp shows its quad only then). Set by LoadWideArt.
bool KbmKeyboard();

// The pictures of the race keys that take those pictures' places after a rebind (app\binding_pictures.h,
// drawn by app\key_prompt_art.cpp): the KEYBOARD + MOUSE page's race list per layout (the renderer's
// layout pictures 2 and 3, the keyboard pictures' quad) and HOW TO PLAY's six-key card (a quad of its
// own shape, binding_pictures::kCard*). Whether LoadWideArt gave the renderer their images (empty until
// drawn), their names, and the list's size and look (the keyboard picture's).
bool KbmList();
bool HowToPlayCard();
const char* KbmListName(int layout);
const char* HowToPlayCardName();
binding_pictures::ListLook KbmListLook();

// A PNG from the art folder (fm4_wide_art_dir; `relative` inside it), as 8-bit RGBA rows in its own
// channel order. False when there is no such file or it cannot be read (any thread).
bool LoadArtImage(const std::filesystem::path& relative, uint32_t* width, uint32_t* height,
                  std::vector<uint8_t>* rgba);

}  // namespace fm4::gpu
