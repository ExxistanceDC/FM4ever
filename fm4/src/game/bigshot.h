// Photo mode's BigShot, saved to the PC: the size item
// (RB: STANDARD / BIG SHOT) shown again offline, the game's own 3840x2160 tiled capture, and its BMP
// saved as a PNG in the screenshots folder in place of the forzamotorsport.net upload.
#pragma once

#include <cstdint>
#include <filesystem>

#include <rex/ppc/context.h>

namespace fm4::bigshot {

// The host folder of the game's cache: device, where the capture writes its BMP (Fm4App's
// MountCacheDevices, before the game starts).
void SetCacheFolder(const std::filesystem::path& folder);

// The BigShot texts of the carflow string table in FM4ever's words (no upload, the Screenshots
// folder): called by the string lookup's hook (pc_settings_menu.cpp, sub_822B1A18) first; true
// when the lookup was answered (out holds the string, r3 = out).
bool OverrideString(PPCContext& ctx, uint8_t* base);

}  // namespace fm4::bigshot
