// FM4ever's version as the screens show it: the mode
// select's button bar, left end (app\options_prompt.cpp) and the title's bottom-right corner (app\title_version.cpp).
#pragma once

namespace fm4::version_text {

// "FM4ever 0.7.0" (FM4EVER_VERSION): the end-user build's text, and the title corner's in every build (the corner has
// no room for the development build's longer one).
const char* Short();

// The development build: "FM4ever 0.7.0 dev · build <commit>-modified" (the build id the log's first line names; the
// dot is Latin-1's middle dot, as FM4's font draws it). The end-user build (and the development build with the test
// aid fm4_debug_version_end_user): Short().
const char* Full();

}  // namespace fm4::version_text
