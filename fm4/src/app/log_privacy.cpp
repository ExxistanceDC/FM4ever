// The log filter without the signed-in profile; see log_privacy.h.
#include "app/log_privacy.h"

#include <memory>
#include <mutex>

#include <fm4setup/private_text.h>
#include <rex/cvar.h>

namespace fm4::log_privacy {

namespace {
std::mutex g_mutex;
std::shared_ptr<const Profile> g_profile;
}  // namespace

void SetProfileFromSettings() {
  auto profile = std::make_shared<const Profile>(
      MakeProfile(rex::cvar::GetFlagByName("user_xuid"), rex::cvar::GetFlagByName("user_gamertag")));
  std::lock_guard lock(g_mutex);
  g_profile = std::move(profile);
}

bool Filter(std::string_view text, std::string& out) {
  std::string shortened;
  const bool folders = fm4setup::PrivateText(text, shortened);
  std::shared_ptr<const Profile> profile;
  {
    std::lock_guard lock(g_mutex);
    profile = g_profile;
  }
  if (profile && MaskProfile(folders ? std::string_view(shortened) : text, *profile, out)) return true;
  if (!folders) return false;
  out = std::move(shortened);
  return true;
}

}  // namespace fm4::log_privacy
