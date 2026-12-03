// The new texts of the online achievements made earnable offline; see offline_achievements_text.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::offline_achievements {

// The rewritten achievements' texts in the loaded achievement table (after dlc_achievements::Apply).
void ApplyAchievementTexts();

// sub_823A4410 returned `text` for string `id`: FM4ever's guest copy of the rewritten TITLE DETAILS text when
// it is one of the rewritten titles' and the game's own wording; 0 = leave it.
uint32_t ReplaceTitleText(PPCContext& ctx, uint8_t* base, uint32_t id, uint32_t text);

}  // namespace fm4::offline_achievements
