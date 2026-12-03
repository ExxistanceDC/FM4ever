// A car whose wheel package carries a rear wheel model of
// its own keeps it on the rear axle (game\rear_wheel.cpp).
#pragma once

#include <filesystem>

namespace fm4::rear_wheel {

// At start: where the content packages are (<user data>\0000000000000000\<title>\00000002); the markers
// (Media\DLCZips\<tag>_pri_65\Media\Wheels\<wheel MediaName>\RearWheel.xml) are read from their loose folders.
void Initialize(const std::filesystem::path& content_packages);

}  // namespace fm4::rear_wheel
