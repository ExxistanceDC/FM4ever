#include "gpu/wide_art.h"

#if defined(_WIN32)
// WIC (the PNG decoder); first, so no header brings in min/max macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
// Elsewhere (the Linux build) stb_image as the SDK vendors it (public domain / MIT), static to this file.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <cmath>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#include "app/game_font.h"
#include "app/game_ui_art.h"
#include "app/key_prompt_art.h"
#include "app/key_prompts.h"
#include "game/kbm_keyboard.h"
#include "app/path_text.h"
#include "gpu/port_label_art.h"

REXCVAR_DEFINE_BOOL(fm4_wide_art, true, "FM4",
                    "Ultrawide: full-screen pictures with a wider version (fm4_wide_art_dir) are "
                    "drawn with it on screens wider than 16:9 - not stretched, and the screen is "
                    "not kept at 16:9 for them");
REXCVAR_DEFINE_STRING(fm4_wide_art_dir, "", "FM4",
                      "Ultrawide: the folder with the wider versions of full-screen pictures (PNG, "
                      "32:9 or any shape wider than 16:9; cropped around the centre to the screen)");

namespace fm4::gpu {

namespace {

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;
#endif
using rex::graphics::xenos::TextureFormat;

std::atomic<float> g_title_panel_reach{0.0f};  // TitlePanelReach
std::atomic<bool> g_howto_keyboard[2];         // HowToPlayKeyboard: numpad, no numpad
std::atomic<bool> g_kbm_keyboard{false};       // KbmKeyboard
std::atomic<bool> g_kbm_list{false};           // KbmList
std::atomic<bool> g_howto_card{false};         // HowToPlayCard
// PromptWideAspect: by style and file, written once by LoadWideArt before any reader.
std::mutex g_wide_mutex;
std::map<std::pair<uint32_t, std::string>, float> g_wide_aspects;

// FM4's full-screen pictures with wider versions. Originals from the F10 dump of the
// mode select screen (`fpk texture`): draw 138, the background with the
// world map, and draw 130, the FM logo screen (covered by the background there; shown in the
// transitions). Both 8-bit RGBA (k_8_8_8_8_AS_16_16_16_16), tiled; the hash is XXH3 of the base
// level's recorded bytes.
//
// The title screen's car panels (draws 43-46 of the title screen's frames,
// in that order: the black "4", then the photos front, rear, headlight, all 649x720 8-bit RGBA, the
// same alpha): wide images that continue them to the right at their scale, drawn by the title
// layout (renderer\exec\executor.cpp, TitlePanelMap). Their PNGs hold natural colours; the
// panels' texels are stored B, G, R, A (fetch swizzle 0x60A reads them back as RGBA), so red and
// blue are swapped on loading. The photos (panels 2-6) are the `_matched` versions: colour-matched to
// Turn 10's originals (one curve for 2-5, the engine its own).

using renderer::exec::WideArtKind;
struct Original {
  const char* name;
  uint32_t width, height;
  TextureFormat format;
  uint64_t hash;
  const char* file;
  WideArtKind kind = WideArtKind::kFullScreen;
  bool natural_colours = false;
  bool title_background = false;  // the title's (and mode select's) map: WideArtImage
};
constexpr Original kOriginals[] = {
    {"mode select background", 1280, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0xCFA7C59A653B0068ull, "mode-select-background-32x9-5120x1440.png", WideArtKind::kFullScreen,
     false, true},
    {"FM logo screen", 800, 500, TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0xE1C9295D0DD69683ull,
     "fm-logo-screen-32x9-5120x1440.png"},
    {"title panel 1 (the black 4)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0x4B8A3F7362E2CBE3ull, "title/title-panel1-black-4-wide.png", WideArtKind::kTitlePanel, true},
    {"title panel 2 (the 458's front)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0xB7D35050D0EEA565ull, "title/title-panel2-458-front-wide_matched.png",
     WideArtKind::kTitlePanel, true},
    {"title panel 3 (the 458's rear)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0x180ADD50A7AA85AAull, "title/title-panel3-458-rear-wide_matched.png", WideArtKind::kTitlePanel,
     true},
    {"title panel 4 (the 458's headlight)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0x051A220FACF07FE4ull, "title/title-panel4-458-headlight-wide_matched.png",
     WideArtKind::kTitlePanel, true},
    // Splash_Image4 in Media\UI\Textures.zip UI4/Splash/ (its camera solved as the other panels').
    {"title panel 5 (the 458's left front wheel)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0x66B0BF1DD3C152D8ull, "title/title-panel5-458-wheel-wide_matched.png",
     WideArtKind::kTitlePanel, true},
    // Splash_Image5: the engine, rendered alone on black in Autovista (fm4_debug_draw_only_vertices,
    // the camera solved as the; the player's edit of the composed panel).
    {"title panel 6 (the 458's engine)", 649, 720, TextureFormat::k_8_8_8_8_AS_16_16_16_16,
     0xF14A48B56585BBFAull, "title/title-panel6-458-engine-wide_edit_matched.png",
     WideArtKind::kTitlePanel, true},
    // The title's logo (503x292 at x 140.5-643.5): made
    // "4EVER"; a same-shape replacement, at every aspect ratio.
    {"title logo (FM4ever)", 503, 292, TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x05C11A2D56937BB5ull,
     "title/title-logo-fm4ever.png", WideArtKind::kReplacement, true},
    // The menus' header logo "FORZA MOTORSPORT | 4" (580x75, one texture; mode select dump frame
    // 2295, draw 140, swizzle 3012 as the title logo's): the "4" made the title's "4EVER", the
    // wordmark and divider kept.
    {"header logo (FM4ever)", 580, 75, TextureFormat::k_8_8_8_8_AS_16_16_16_16, 0x545B0E6B95A47378ull,
     "header/header-logo-fm4ever.png", WideArtKind::kReplacement, true},
};

// The controller prompts and pictures: the game's prompt icons and its four pad pictures,
// replaced per controller style (app\pad_style.h; the renderer draws the style in use, and the
// original where that style has no image). The images are in the art folder's prompts\<style>\:
// the icons (Kenney's CC0 Input Prompts) for the PlayStation and
// Nintendo styles only - the Xbox style keeps the game's own; the pad pictures and the how-to-play
// screen's six callout lines for all three styles (the pictures lose the 360's logo in every
// style: the decision), assembled by setup from the player's own files and FM4ever's
// pad drawings.
//
// Originals: Media\UI\Textures.zip UI4\..., all one mip level and tiled; the hash is XXH3 of the base
// level as the GPU reads it (checked on the baseline captures where they are drawn: the face
// buttons, Back and the left stick, the how-to-play pad and its lines in 1750-menu-how-to-play; the
// others computed from the archive the same way). The 8-bit RGBA icons are stored B, G, R, A
// (fetch swizzle 3012, as the title logo's): their PNGs hold natural colours, swapped on loading.
// The DXT ones decode to R, G, B, A (swizzle 3210).
struct StyledOriginal {
  const char* name;
  uint32_t width, height;
  TextureFormat format;
  uint64_t hash;
  const char* file;     // in prompts\<style>\ .
  bool icon;            // an icon (PlayStation and Nintendo only), else a picture (every style)
  bool stretch = false;  // the keyboard's long key: drawn stretched to its picture's shape (keyboard styles)
};
constexpr TextureFormat k8888 = TextureFormat::k_8_8_8_8_AS_16_16_16_16;
constexpr TextureFormat kDxt5 = TextureFormat::k_DXT4_5_AS_16_16_16_16;
constexpr TextureFormat kDxt1 = TextureFormat::k_DXT1_AS_16_16_16_16;
constexpr StyledOriginal kPromptOriginals[] = {
    {"A button", 32, 32, k8888, 0x95644C0B2202BE17ull, "a.png", true},
    {"B button", 32, 32, k8888, 0x9771F6078D7987A1ull, "b.png", true},
    {"X button", 32, 32, k8888, 0x1EC69B9D65DDD2B3ull, "x.png", true},
    {"Y button", 32, 32, k8888, 0xC648C3FE18F64E01ull, "y.png", true},
    {"START", 32, 32, k8888, 0x6245AF2EFC04F58Bull, "start.png", true},
    {"BACK", 32, 32, k8888, 0x17C1AE990D455570ull, "back.png", true},
    {"left trigger", 32, 32, k8888, 0x4662CDEF6060D57Bull, "lt.png", true},
    {"right trigger", 32, 32, k8888, 0x9C06AB574F6AE213ull, "rt.png", true},
    {"right bumper", 32, 32, k8888, 0xBA4F89DC6958FCD9ull, "rb.png", true},
    {"left stick", 32, 32, k8888, 0xE7A4008712E274C4ull, "ls.png", true},
    {"right stick", 32, 32, k8888, 0x7FF5B760320B0C5Cull, "rs.png", true},
    {"D-pad", 32, 32, k8888, 0xC7C7DE09E4CDC965ull, "dpad.png", true},
    {"D-pad left / right", 32, 32, k8888, 0xCB8C60191B5A0637ull, "dpad_lr.png", true},
    {"HUD D-pad left", 19, 19, kDxt5, 0x8CB7E04F9222240Bull, "hud_dpad_left.png", true},
    {"HUD D-pad up / down", 24, 24, kDxt5, 0xFB02191771A0263Bull, "hud_dpad_updown.png", true},
    {"tab LB", 48, 18, k8888, 0xF21FA96B358E26C9ull, "tab_lb.png", true},
    {"tab LB lit", 48, 18, k8888, 0xC44CFE680499B914ull, "tab_lbh.png", true},
    {"tab RB", 48, 18, k8888, 0x1BCA33AA8CDEB5D6ull, "tab_rb.png", true},
    {"tab RB lit", 48, 18, k8888, 0xF155F1DBE1E10C00ull, "tab_rbh.png", true},
    // DynamicLoading\: the how-to-play pad and its six callout lines; the loading picture with the
    // pad and its labels baked in. Options\: the CONTROLLER page's pad and the Autovista tutorial's.
    {"how-to-play pad", 512, 512, kDxt5, 0x19D276EA449E8C54ull, "howto_pad.png", false},
    {"how-to-play line A", 128, 32, kDxt5, 0x87C251F6FFE0E5EEull, "howto_line_a.png", false},
    {"how-to-play line Y", 128, 32, kDxt5, 0xBEEF6090A4917893ull, "howto_line_y.png", false},
    {"how-to-play line left stick", 128, 16, kDxt5, 0x2F6024F3D344618Dull,
     "howto_line_lthumb.png", false},
    {"how-to-play line left trigger", 64, 128, kDxt5, 0x620C98F5C4521BCDull,
     "howto_line_ltrigger.png", false},
    {"how-to-play line right trigger", 64, 32, kDxt5, 0xD84B8F90C67772F4ull,
     "howto_line_rtrigger.png", false},
    {"how-to-play line BACK", 16, 256, kDxt5, 0x402EE2E334FFA027ull, "howto_line_back.png", false},
    {"loading pad picture", 1280, 582, kDxt1, 0x512690E1400B892Bull, "loading.png", false},
    {"CONTROLLER page pad", 416, 256, k8888, 0x4BE0A7379D8C8A15ull, "controller_page.png", false},
    {"Autovista tutorial pad", 205, 125, k8888, 0x2F8C9CD3A2E6FFCEull, "autovista.png", false},
    // The keyboard's long key in a help bar (game\prompt_keys.cpp): the bar gives its A icon this
    // texture instead, UI4\Common\E3_Arrow (15x21), which no scene and no code of the game names, so its draws
    // are the bars' long keys alone; drawn as the set's wide A key (ENTER, NUM 0, SPACE), stretched to its shape.
    {"long key in a help bar", 15, 21, k8888, 0xCEEA45332AAEB6F4ull, "wide/a.png", true, true},
};
// The style folders, by the renderer's style index (pad_style::RendererIndex): Xbox, PlayStation,
// Nintendo, and Nintendo with SWAP A / B on (the confirm prompt is Nintendo's A, the right-hand
// button; a file missing there is taken from nintendo\); then the keyboard's four sets of keys: the
// menus, a race in the numpad and the no-numpad layout, the free cameras. The keyboard's keys are no files: they are
// composed from the key bindings with the cap library (app\key_prompt_art.h), their names the
// sets' names; wide\a.png, the help bars' A as a wide key when its key is long (game\prompt_keys.cpp). The keyboard\
// folder holds only the KEYBOARD + MOUSE and HOW TO PLAY pictures.
constexpr const char* kStyleFolders[] = {"xbox",     "playstation",   "nintendo",               "nintendo_swap",
                                         "keyboard", "keyboard_race", "keyboard_race_nonumpad", "keyboard_camera"};
constexpr int kNintendoStyle = 2, kNintendoSwapStyle = 3, kKeyboardStyle = 4;

#if defined(_WIN32)
// 8-bit RGBA rows of a PNG (or any image WIC reads).
bool Decode(const std::filesystem::path& path, uint32_t* width, uint32_t* height,
            std::vector<uint8_t>* rgba) {
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory)))) {
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return false;
  }
  UINT w = 0, h = 0;
  if (FAILED(converter->GetSize(&w, &h)) || !w || !h) return false;
  rgba->resize(size_t(w) * h * 4);
  if (FAILED(converter->CopyPixels(nullptr, w * 4, UINT(rgba->size()), rgba->data()))) return false;
  *width = w;
  *height = h;
  return true;
}
#else
// 8-bit RGBA rows of a PNG.
bool Decode(const std::filesystem::path& path, uint32_t* width, uint32_t* height,
            std::vector<uint8_t>* rgba) {
  int w = 0, h = 0, channels = 0;
  stbi_uc* pixels = stbi_load(fm4::PathText(path).c_str(), &w, &h, &channels, 4);
  if (!pixels) return false;
  if (w <= 0 || h <= 0) {
    stbi_image_free(pixels);
    return false;
  }
  rgba->assign(pixels, pixels + size_t(w) * size_t(h) * 4);
  stbi_image_free(pixels);
  *width = uint32_t(w);
  *height = uint32_t(h);
  return true;
}
#endif

// COM for WIC on this thread while it lives (it may be initialized already, in either model).
struct ComScope {
#if defined(_WIN32)
  ComScope() : result(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
  ~ComScope() {
    if (SUCCEEDED(result)) CoUninitialize();
  }
  HRESULT result;
#endif
};

// The KEYBOARD + MOUSE page's keyboard (game\kbm_keyboard.cpp): the page's
// scene makes the quad of its button bar's lobby talk icon the picture's shape and shows it. The icon's texture is
// the scene's image path, M_Map\M_LOB_Mic_Full (a speaker, 32x32 DXT5, decoding to R, G, B, A; XXH3 of the archive's
// payload, as the prompts' originals). The renderer draws the KEYBOARD LAYOUT's picture on a quad of that shape while
// the page is up (kbm_keyboard::RendererLayout), on that texture or - by its shape and size alone - on any other,
// and never the icon itself then; nothing on a quad of that shape otherwise. The pictures (keys, lines, ticks) are
// the art folder's; their labels are drawn in at start-up in FM4's font A, read from the player's Fonts.zip.
#include "gpu/kbm_keyboard_labels.inc"
constexpr uint32_t kMicWidth = 32, kMicHeight = 32;
constexpr uint64_t kMicHash = 0xF25BB2A367D45C7Dull;

// The labels into the picture (8-bit RGBA rows, natural colours): false when FM4's font cannot be read.
bool DrawKbmLabels(std::span<const KbmLabel> labels, uint32_t width, uint32_t height, std::vector<uint8_t>* rgba) {
  const game_font::Font* font = game_font::Get(game_font::Face::kA);
  if (!font) return false;
  game_ui_art::Image cover;
  cover.width = width;
  cover.height = height;
  cover.rgba.assign(size_t(width) * height * 4, 0);
  const float cap = game_font::CapHeight(font);
  for (const KbmLabel& label : labels) {
    std::u16string text;
    for (const char* c = label.text; *c; ++c) text.push_back(char16_t(uint8_t(*c)));
    const float advance = game_font::Advance(font, text);
    if (advance <= 0.0f) continue;
    // The art keeps 0.55 em a character beside each tick (font A's capitals take 0.41-0.50): smaller only if not.
    const float room = (label.side == 0 ? float(width) - label.x : label.x) - 2.0f;
    const float em = std::min(kKbmLabelEm, room / advance);
    if (em < 1.0f) continue;
    const float x = label.side == 0 ? label.x : label.x - advance * em;
    game_font::Draw(font, text, em, x, label.y + cap * em / 2.0f, &cover);
  }
  for (size_t i = 0; i < size_t(width) * height; ++i) {
    const float a = cover.rgba[i * 4 + 3] / 255.0f;
    if (a <= 0.0f) continue;
    uint8_t* p = rgba->data() + i * 4;
    const float under = p[3] / 255.0f * (1.0f - a);
    const float out = a + under;
    for (int c = 0; c < 3; ++c) p[c] = uint8_t(std::lround((kKbmLabelColour[c] * a + p[c] * under) / out));
    p[3] = uint8_t(std::lround(out * 255.0f));
  }
  return true;
}

void LoadKbmKeyboard(const std::filesystem::path& dir, std::vector<renderer::exec::WideArtImage>* images) {
  struct Layout {
    const char* file;
    std::span<const KbmLabel> labels;
  };
  static constexpr Layout kLayouts[] = {{"kbm_keyboard_numpad.png", kKbmLabelsNumpad},
                                        {"kbm_keyboard_nonumpad.png", kKbmLabelsNoNumpad}};
  for (const Layout& l : kLayouts) {
    std::error_code ec;
    if (!std::filesystem::exists(dir / "prompts" / kStyleFolders[kKeyboardStyle] / l.file, ec)) return;
  }
  // The two layouts at once (each its own decode and labels; the font is read once).
  renderer::exec::WideArtImage loaded[2];
  bool ok[2] = {false, false};
  auto load = [&](int layout) {
    const Layout& l = kLayouts[layout];
    const ComScope com;
    renderer::exec::WideArtImage& image = loaded[layout];
    image.name = fmt::format("KEYBOARD + MOUSE keyboard ({})", l.file);
    image.kind = WideArtKind::kReplacement;
    image.width = kMicWidth;
    image.height = kMicHeight;
    image.format = kDxt5;
    image.hash = kMicHash;
    image.layout = layout;
    const std::filesystem::path path = dir / "prompts" / kStyleFolders[kKeyboardStyle] / l.file;
    if (!Decode(path, &image.image_width, &image.image_height, &image.rgba)) {
      REXLOG_WARN("[wide art] {}: cannot read {}", image.name, fm4::PathText(path));
      return;
    }
    if (image.image_width != kKbmPictureWidth || image.image_height != kKbmPictureHeight) {
      REXLOG_WARN("[wide art] {}: {}x{}, not the {}x{} its labels are placed for; not used", image.name,
                  image.image_width, image.image_height, kKbmPictureWidth, kKbmPictureHeight);
      return;
    }
    if (!DrawKbmLabels(l.labels, image.image_width, image.image_height, &image.rgba)) return;
    image.quad_aspect = float(image.image_width) / float(image.image_height);
    image.quad_width = float(image.image_width) / kKbmPixelsPerUnit;
    ok[layout] = true;
  };
  std::thread other(load, 1);
  load(0);
  other.join();
  if (!ok[0] || !ok[1]) {
    REXLOG_WARN("[wide art] the KEYBOARD + MOUSE page's keyboard pictures not used (FM4's font or a picture could "
                "not be read)");
    return;
  }
  // The race lists that take a picture's place after a rebind: layout pictures 2 and 3 on the
  // same quad, empty until app\key_prompt_art.cpp draws them (renderer::exec::ReplaceWideArtImage by name).
  for (int layout = 0; layout < 2; ++layout) {
    renderer::exec::WideArtImage list;
    list.name = KbmListName(layout);
    list.kind = WideArtKind::kReplacement;
    list.width = kMicWidth;
    list.height = kMicHeight;
    list.format = kDxt5;
    list.hash = kMicHash;
    list.layout = binding_pictures::kListPicture + layout;
    list.quad_aspect = loaded[layout].quad_aspect;
    list.quad_width = loaded[layout].quad_width;
    list.image_width = list.image_height = 1;
    list.rgba.assign(4, 0);
    images->push_back(std::move(list));
  }
  for (renderer::exec::WideArtImage& image : loaded) images->push_back(std::move(image));
  renderer::exec::SetKeyboardPictureSource(&kbm_keyboard::RendererLayout);
  g_kbm_keyboard = true;
  g_kbm_list = true;
  REXLOG_INFO("[wide art] the KEYBOARD + MOUSE page's keyboard pictures loaded ({}x{}, labels in FM4's font)",
              kKbmPictureWidth, kKbmPictureHeight);
}

// A keyboard set's picture of `file` as the key bindings make it now.
bool ComposedPicture(int style, const char* file, key_caps::Image* out) {
  if (style < kKeyboardStyle || style >= int(std::size(kStyleFolders))) return false;
  for (size_t p = 0; p < key_prompts::kPictureCount; ++p) {
    if (std::strcmp(key_prompts::PictureFile(key_prompts::Picture(p)), file) != 0) continue;
    return key_prompt_art::Picture(key_prompts::Set(style - kKeyboardStyle), key_prompts::Picture(p), out);
  }
  return false;
}

}  // namespace

std::filesystem::path ArtFolder() {
  return fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_wide_art_dir));
}

bool KeyboardPromptImage(uint32_t style, const char* file, std::string* name, bool* swap_red_blue) {
  if (style < uint32_t(kKeyboardStyle) || style >= std::size(kStyleFolders)) return false;
  for (const StyledOriginal& original : kPromptOriginals) {
    if (!original.icon || std::strcmp(original.file, file) != 0) continue;
    *name = fmt::format("{} ({})", original.name, kStyleFolders[style]);
    *swap_red_blue = original.format == k8888;
    return true;
  }
  return false;
}

void SetPromptWideAspect(uint32_t style, const char* file, float aspect) {
  std::lock_guard lock(g_wide_mutex);
  g_wide_aspects[{style, file}] = aspect;
}

std::vector<renderer::exec::WideArtImage> LoadWideArt() {
  std::vector<renderer::exec::WideArtImage> images;
  // The source game labels on ported cars' tiles: made from the game's own files, no art folder needed.
  AddPortLabelArt(&images);
  // A relative folder is the exe's: the release ships art\ beside FM4ever.exe, and a
  // shortcut's working folder must not lose it.
  const std::filesystem::path dir =
      fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_wide_art_dir));
  if (dir.empty()) return images;
  const ComScope com;
  // fm4_wide_art turns off the ultrawide pictures only, not the controller prompts below.
  for (const Original& original : kOriginals) {
    if (!REXCVAR_GET(fm4_wide_art)) break;
    const std::filesystem::path path = dir / original.file;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) continue;
    renderer::exec::WideArtImage image;
    image.name = original.name;
    image.kind = original.kind;
    image.title_background = original.title_background;
    image.width = original.width;
    image.height = original.height;
    image.format = original.format;
    image.hash = original.hash;
    if (!Decode(path, &image.image_width, &image.image_height, &image.rgba)) {
      REXLOG_WARN("[wide art] {}: cannot read {}", original.name, fm4::PathText(path));
      continue;
    }
    // A title panel continues the original at its scale: at least as wide in proportion. A
    // replacement has the original's proportions (any scale; within a pixel).
    const uint64_t across = uint64_t(image.image_width) * original.height;
    const uint64_t down = uint64_t(image.image_height) * original.width;
    bool fits = true;
    if (original.kind == WideArtKind::kTitlePanel) {
      fits = across >= down;
    } else if (original.kind == WideArtKind::kReplacement) {
      fits = (across > down ? across - down : down - across) <=
             std::max<uint64_t>(original.width, original.height);
    } else {
      fits = image.image_width * 9 >= image.image_height * 16;
    }
    if (!fits) {
      REXLOG_WARN("[wide art] {}: {} is {}x{}, not the shape it must be for the {}x{} original; "
                  "not used", original.name, fm4::PathText(path), image.image_width,
                  image.image_height, original.width, original.height);
      continue;
    }
    if (original.natural_colours) {
      for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) std::swap(image.rgba[i], image.rgba[i + 2]);
    }
    if (original.kind == WideArtKind::kTitlePanel) {
      const float reach = float(image.image_width) * float(original.height) /
                          (float(image.image_height) * float(original.width));
      g_title_panel_reach = std::max(g_title_panel_reach.load(), reach);
    }
    images.push_back(std::move(image));
  }
  // The controller prompts and pictures, per style.
  size_t prompts = 0;
  for (int style = 0; style < int(std::size(kStyleFolders)); ++style) {
    for (const StyledOriginal& original : kPromptOriginals) {
      if (original.icon && style == 0) continue;  // the Xbox style keeps the game's own icons
      if (original.stretch && style < kKeyboardStyle) continue;
      // The keyboard's keys: composed from the bindings with the cap library
      // (app\key_prompt_art.h); without the library none (the game's own pictures are drawn).
      key_caps::Image composed;
      const bool keyboard_key = style >= kKeyboardStyle && original.icon;
      const bool from_keys =
          keyboard_key && key_prompt_art::Ready() && ComposedPicture(style, original.file, &composed);
      if (keyboard_key && !from_keys) continue;
      std::filesystem::path path = dir / "prompts" / kStyleFolders[style] / original.file;
      std::error_code ec;
      if (!std::filesystem::exists(path, ec) && style == kNintendoSwapStyle) {
        path = dir / "prompts" / kStyleFolders[kNintendoStyle] / original.file;
      }
      // The pad pictures with the keyboard: the Xbox style's (no keyboard pictures), not the game's 360 pad.
      if (!std::filesystem::exists(path, ec) && style >= kKeyboardStyle && !original.icon) {
        path = dir / "prompts" / kStyleFolders[0] / original.file;
      }
      if (!from_keys && !std::filesystem::exists(path, ec)) continue;
      renderer::exec::WideArtImage image;
      image.name = fmt::format("{} ({})", original.name, kStyleFolders[style]);
      image.kind = WideArtKind::kReplacement;
      image.style = style;
      image.width = original.width;
      image.height = original.height;
      image.format = original.format;
      image.hash = original.hash;
      image.stretch = original.stretch;
      if (from_keys) {
        image.image_width = composed.width;
        image.image_height = composed.height;
        image.rgba = std::move(composed.rgba);
      } else if (!Decode(path, &image.image_width, &image.image_height, &image.rgba)) {
        REXLOG_WARN("[wide art] {}: cannot read {}", image.name, fm4::PathText(path));
        continue;
      }
      if (original.stretch) {
        std::lock_guard lock(g_wide_mutex);
        g_wide_aspects[{uint32_t(style), "a.png"}] = float(image.image_width) / float(image.image_height);
      }
      // The original's proportions (any scale), within a pixel of the original.
      const uint64_t across = uint64_t(image.image_width) * original.height;
      const uint64_t down = uint64_t(image.image_height) * original.width;
      if (!original.stretch && (across > down ? across - down : down - across) >
          std::max<uint64_t>(original.width, original.height) * image.image_width / original.width) {
        REXLOG_WARN("[wide art] {}: {} is {}x{}, not the shape of the {}x{} original; not used",
                    image.name, fm4::PathText(path), image.image_width, image.image_height,
                    original.width, original.height);
        continue;
      }
      if (original.format == k8888) {
        for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) std::swap(image.rgba[i], image.rgba[i + 2]);
      }
      images.push_back(std::move(image));
      ++prompts;
    }
  }
  if (prompts) REXLOG_INFO("[wide art] {} controller prompt and picture images loaded", prompts);
  // The long key's texture with a pad's prompts: a help bar laid out while the keyboard was in use keeps
  // the long key's texture (E3_Arrow, game\prompt_keys.cpp) until it lays itself out again, so after a switch to a
  // pad the style's A is drawn on it, square, never the arrow itself: prompts\<style>\a.png, the Xbox style the
  // game's own A (UI4\A_Button_F3, read from the player's Textures.zip).
  for (const StyledOriginal& original : kPromptOriginals) {
    if (!original.stretch) continue;
    for (int style = 0; style < kKeyboardStyle; ++style) {
      renderer::exec::WideArtImage image;
      image.name = fmt::format("{} as the A of {}", original.name, kStyleFolders[style]);
      image.kind = WideArtKind::kReplacement;
      image.style = style;
      image.width = original.width;
      image.height = original.height;
      image.format = original.format;
      image.hash = original.hash;
      if (style == 0) {
        game_ui_art::Image a;
        if (!game_ui_art::LoadUiTexture("UI4/A_Button_F3.xds", &a) || !a.width || !a.height) continue;
        image.image_width = a.width;
        image.image_height = a.height;
        image.rgba = std::move(a.rgba);
      } else {
        std::filesystem::path path = dir / "prompts" / kStyleFolders[style] / "a.png";
        std::error_code ec;
        if (!std::filesystem::exists(path, ec) && style == kNintendoSwapStyle) {
          path = dir / "prompts" / kStyleFolders[kNintendoStyle] / "a.png";
        }
        if (!std::filesystem::exists(path, ec)) continue;
        if (!Decode(path, &image.image_width, &image.image_height, &image.rgba)) {
          REXLOG_WARN("[wide art] {}: cannot read {}", image.name, fm4::PathText(path));
          continue;
        }
      }
      if (original.format == k8888) {
        for (size_t i = 0; i + 3 < image.rgba.size(); i += 4) std::swap(image.rgba[i], image.rgba[i + 2]);
      }
      images.push_back(std::move(image));
    }
  }
  // HOW TO PLAY with the keyboard (game\howto_keyboard.cpp): the page's picture quad widened to the
  // layout's keyboard; each layout's picture is drawn on a quad of its own shape, whatever the style (the page
  // laid out as it was read), and the pad picture on the game's square one.
  int layout = -1;
  for (const char* file : {"howto_keyboard_numpad.png", "howto_keyboard_nonumpad.png"}) {
    ++layout;
    const StyledOriginal* pad = nullptr;
    for (const StyledOriginal& original : kPromptOriginals) {
      if (std::strcmp(original.file, "howto_pad.png") == 0) pad = &original;
    }
    const std::filesystem::path path = dir / "prompts" / kStyleFolders[kKeyboardStyle] / file;
    std::error_code ec;
    if (!pad || !std::filesystem::exists(path, ec)) continue;
    renderer::exec::WideArtImage image;
    image.name = fmt::format("how-to-play keyboard ({})", file);
    image.kind = WideArtKind::kReplacement;
    image.width = pad->width;
    image.height = pad->height;
    image.format = pad->format;
    image.hash = pad->hash;
    if (!Decode(path, &image.image_width, &image.image_height, &image.rgba) || !image.image_height) {
      REXLOG_WARN("[wide art] {}: cannot read {}", image.name, fm4::PathText(path));
      continue;
    }
    image.quad_aspect = float(image.image_width) / float(image.image_height);
    images.push_back(std::move(image));
    g_howto_keyboard[layout].store(true);
  }
  // HOW TO PLAY's six-key card after a rebind (game\howto_keyboard.cpp makes the pad picture's
  // quad its shape): empty until app\key_prompt_art.cpp draws it.
  for (const StyledOriginal& original : kPromptOriginals) {
    if (std::strcmp(original.file, "howto_pad.png") != 0) continue;
    renderer::exec::WideArtImage card;
    card.name = HowToPlayCardName();
    card.kind = WideArtKind::kReplacement;
    card.width = original.width;
    card.height = original.height;
    card.format = original.format;
    card.hash = original.hash;
    card.quad_aspect = (binding_pictures::kCardRight - binding_pictures::kCardLeft) /
                       (binding_pictures::kCardBottom - binding_pictures::kCardTop);
    card.image_width = card.image_height = 1;
    card.rgba.assign(4, 0);
    images.push_back(std::move(card));
    g_howto_card = true;
  }
  LoadKbmKeyboard(dir, &images);
  // The race keys' pictures drawn for the bindings in force (renderer::exec::ReplaceWideArtImage reaches the images
  // above when the renderer takes them).
  if (g_kbm_list.load() || g_howto_card.load()) key_prompt_art::RefreshBindingArt();
  return images;
}

float TitlePanelReach() { return g_title_panel_reach.load(); }

bool HowToPlayKeyboard(int layout) { return layout >= 0 && layout < 2 && g_howto_keyboard[layout].load(); }

bool KbmKeyboard() { return g_kbm_keyboard.load(); }

bool KbmList() { return g_kbm_list.load(); }

bool HowToPlayCard() { return g_howto_card.load(); }

const char* KbmListName(int layout) {
  return layout == 1 ? "KEYBOARD + MOUSE race list (no numpad)" : "KEYBOARD + MOUSE race list (numpad)";
}

const char* HowToPlayCardName() { return "how-to-play keyboard card"; }

binding_pictures::ListLook KbmListLook() {
  binding_pictures::ListLook look;
  look.width = kKbmPictureWidth;
  look.height = kKbmPictureHeight;
  look.pixels_per_unit = kKbmPixelsPerUnit;
  look.label_em = kKbmLabelEm;
  for (int c = 0; c < 3; ++c) look.label_colour[c] = kKbmLabelColour[c];
  return look;
}

float PromptWideAspect(uint32_t style, const char* file) {
  std::lock_guard lock(g_wide_mutex);
  const auto it = g_wide_aspects.find({style, file});
  return it == g_wide_aspects.end() ? 0.0f : it->second;
}

bool LoadArtImage(const std::filesystem::path& relative, uint32_t* width, uint32_t* height,
                  std::vector<uint8_t>* rgba) {
  const std::filesystem::path dir =
      fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_wide_art_dir));
  if (dir.empty()) return false;
  const std::filesystem::path path = dir / relative;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return false;
  bool ok;
  {
    const ComScope com;
    ok = Decode(path, width, height, rgba);
  }
  if (!ok) REXLOG_WARN("[art] cannot read {}", fm4::PathText(path));
  return ok;
}

}  // namespace fm4::gpu
