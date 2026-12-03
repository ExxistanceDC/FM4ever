// SAVE RESULTS on the benchmark's results page (app\benchmark_results.cpp): the run's
// figures, what it ran at, the PC (CPU, RAM, GPU and its driver, Windows, the display), the build
// and the settings that change the speed, in one plain text file testers can send in, so systems
// can be compared side by side. Nothing in it names the player or their folders (the
// release check): no user name, gamertag, XUID or path.
#pragma once

#include <string>

#include "app/benchmark_results.h"

namespace fm4::benchmark_report {

// The file's text.
std::string Text(const benchmark_results::Results& r);

// Writes Text to the screenshots folder (fm4_screenshot_dir, as F12's pictures) as
// "FM4 benchmark <date> <time>.txt"; returns the file's name alone (no folder), empty if it could
// not be written. Any thread.
std::string Save(const benchmark_results::Results& r);

}  // namespace fm4::benchmark_report
