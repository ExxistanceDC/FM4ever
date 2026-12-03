// A wheel whose package asks for it takes the car's body paint as
// its rim colour while the rims are unpainted (game\rim_paint.cpp).
#pragma once

#include <filesystem>

namespace fm4::rim_paint {

// At start: where the content packages are (<user data>\0000000000000000\<title>\00000002); the sidecars
// (Media\DLCZips\<tag>_pri_65\Media\Wheels\<wheel MediaName>\RimPaint.xml) are read from their loose folders.
void Initialize(const std::filesystem::path& content_packages);

}  // namespace fm4::rim_paint
