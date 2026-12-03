// FM4ever Setup: the palette, sampled from the logos: FM4's red and grey from its
// "FORZA MOTORSPORT 4" wordmark textures, the black, deep red and white from
// FM4ever_logo.png. The status lights stay apart from the brand red: the "Not found"
// red is a light pinkish red, the brand red only fills buttons, bars and markers.
#pragma once

#include <imgui.h>

namespace fm4setup::theme {

constexpr ImU32 Rgb(unsigned rgb, unsigned a = 255) {
  return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, a);
}

inline constexpr ImU32 kBackground = Rgb(0x0A0A0A);
inline constexpr ImU32 kSidebar = Rgb(0x111111);
inline constexpr ImU32 kFooter = Rgb(0x0F0F0F);
inline constexpr ImU32 kPanel = Rgb(0x171718);
inline constexpr ImU32 kGroup = Rgb(0x1C1C1E);
inline constexpr ImU32 kRow = Rgb(0x121213);
inline constexpr ImU32 kRowAlt = Rgb(0x161617);
inline constexpr ImU32 kSelected = Rgb(0x242427);
inline constexpr ImU32 kLine = Rgb(0x29292C);
inline constexpr ImU32 kLine2 = Rgb(0x3A3A3E);
inline constexpr ImU32 kText = Rgb(0xFFFFFF);
inline constexpr ImU32 kMuted = Rgb(0xA9A9AE);
inline constexpr ImU32 kDim = Rgb(0x6E6E74);
inline constexpr ImU32 kAccent = Rgb(0xEC1B12);   // FM4's red
inline constexpr ImU32 kDeepRed = Rgb(0xB80101);  // FM4ever logo
inline constexpr ImU32 kFm4Grey = Rgb(0xC2C2C5);  // FM4's "MOTORSPORT" grey
inline constexpr ImU32 kButton = Rgb(0x222225);
inline constexpr ImU32 kField = Rgb(0x050505);
// Status lights.
inline constexpr ImU32 kGreen = Rgb(0x3CCF6E);
inline constexpr ImU32 kYellow = Rgb(0xF5C12E);
inline constexpr ImU32 kRed = Rgb(0xFF5C7A);
inline constexpr ImU32 kNotProvided = Rgb(0x8A8A90);
inline constexpr ImU32 kAmber = Rgb(0xFFD77A);  // "Needed by" (a pack ported cars need)

inline ImVec4 V(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }

}  // namespace fm4setup::theme
