// FM4ever's version as the screens show it; see version_text.h.
#include "app/version_text.h"

#include <rex/cvar.h>

#include "app/dev_tools.h"
#include "fm4ever_version.h"

FM4_DEV_CVAR_BOOL(fm4_debug_version_end_user, false, "FM4",
                  "Test aid: the mode select's version as the end-user build shows it (FM4ever and the "
                  "version alone, no build id)");

namespace fm4::version_text {

const char* Short() { return FM4EVER_NAME " " FM4EVER_VERSION; }

const char* Full() {
#if FM4EVER_DEV_TOOLS
  // (Text bytes are Latin-1 to popup_look's font: \xB7 is the middle dot.)
  static constexpr const char* kDev = FM4EVER_NAME " " FM4EVER_VERSION " dev \xB7 build " FM4EVER_BUILD_ID;
  return REXCVAR_GET(fm4_debug_version_end_user) ? Short() : kDev;
#else
  return Short();
#endif
}

}  // namespace fm4::version_text
