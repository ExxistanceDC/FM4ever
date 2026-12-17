// Aftermarket rims at a car's own rim size below 14 inches, their faces flush with its tyres, for a car whose package
// asks for it (game\small_rim.cpp).
#pragma once

#include <filesystem>

namespace fm4::small_rim {

// At start: where the content packages are (<user data>\0000000000000000\<title>\00000002); the cars' SmallRim.xml
// (Media\DLCZips\<tag>_pri_65\Media\Wheels\<car MediaName>\SmallRim.xml) are read from their loose folders.
void Initialize(const std::filesystem::path& content_packages);

}  // namespace fm4::small_rim
