// The game's text entry (naming a replay, a tune, a livery: XamShowKeyboardUI) and its message
// boxes (XamShowMessageBoxUI), drawn in FM4's style: the Xbox 360's on-screen keyboard
// laid out as the 360 had it - prompt, text field, 10 x 4 keys, Cursor / Symbols / Caps and
// Cursor / Accents / Done columns, Backspace and Space - on FM4's dark panels with its red
// accents, large and centred. The pad drives it as on the 360, a physical keyboard types straight
// into the field and the mouse can click keys. The SDK still runs the calls (the overlapped
// completion the game waits on, the result buffer); this only replaces their drawing, through the
// SDK's SetKeyboardUIFactory / SetMessageBoxUIFactory. fm4_text_entry_style = "sdk" brings back
// the SDK's own small dialogs (the baseline).
#pragma once

struct ImFontAtlas;

namespace fm4::text_entry {

// Adds the dialogs' fonts to the SDK's ImGui atlas (ReXApp::OnConfigureFonts): Windows' Arial
// Bold and Arial, the nearest system fonts to FM4's Swiss 721 (the game's own fonts are vector
// fonts in a format of its own, Media\UI\Fonts.zip, that ImGui cannot read). Rasterized at the
// sizes the window calls for: the dialogs ask the SDK to rebuild the atlas when the window's size
// changes (ImGuiDrawer::RequestFontRebuild), which calls this again.
void ConfigureFonts(ImFontAtlas* atlas);

// Hands the SDK the dialogs' drawing; before the title runs.
void Install();

// fm4_text_entry_test = "<seconds>:<dialog>[,<dialog>...]" (dialog: keyboard or message): that
// many seconds after the title starts, opens each dialog in turn through the game's own system
// calls (on a kernel thread, with guest memory, as the game does) and logs what the game would
// get back. For testing without reaching a text entry in the menus.
void StartTest();

}  // namespace fm4::text_entry
