// The achievements a content pack adds; see dlc_achievements.h.
//
// Installed packages are folders under the user data root: <root>\<profile>\<title id>\00000002\
// <package>\ (Marketplace Content, content type 2); a pack that adds achievements has the title's
// whole table, an XDBF file (as the executable's resource), as spa.bin there.
#include "app/dlc_achievements.h"
#include "app/path_text.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/flags.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/xdbf_utils.h>
#include <rex/system/xam/content_manager.h>

namespace fm4::dlc_achievements {
namespace {

std::mutex g_mutex;
std::shared_ptr<const std::vector<uint8_t>> g_table;  // under g_mutex

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::vector<uint8_t> bytes;
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size < 24 || size > (64u << 20)) return bytes;
  std::ifstream in(path, std::ios::binary);
  bytes.resize(size_t(size));
  if (!in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()))) bytes.clear();
  return bytes;
}

}  // namespace

void Apply() {
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel || !kernel->emulator()) return;
  const std::filesystem::path root = kernel->emulator()->user_data_root();
  if (root.empty()) return;
  const std::string title = fmt::format("{:08X}", kernel->title_id());
  const size_t current = kernel->loaded_achievements().size();

  // The installed packs' tables; the one with the most achievements wins.
  std::filesystem::path best_path;
  std::vector<uint8_t> best;
  size_t best_count = 0;
  std::error_code ec;
  // Each profile's folder, and the shared content's (XUID 0), which may be in the packs folder.
  std::vector<std::filesystem::path> owners;
  const std::filesystem::path shared = kernel->content_manager()->shared_content_root() / "0000000000000000";
  for (const auto& profile : fm4::FolderEntries(root)) {
    if (profile.is_directory(ec) && profile.path().filename() != "0000000000000000") owners.push_back(profile.path());
  }
  owners.push_back(shared);
  for (const std::filesystem::path& owner : owners) {
    const std::filesystem::path content = owner / title / "00000002";
    if (!std::filesystem::is_directory(content, ec)) continue;
    for (const auto& package : fm4::FolderEntries(content)) {
      const std::filesystem::path spa = package.path() / "spa.bin";
      if (!std::filesystem::is_regular_file(spa, ec)) continue;
      std::vector<uint8_t> bytes = ReadFile(spa);
      const rex::system::util::XdbfGameData db(bytes.data(), bytes.size());
      if (bytes.empty() || !db.is_valid()) continue;
      const size_t count = db.GetAchievements().size();
      if (count > best_count) {
        best_count = count;
        best = std::move(bytes);
        best_path = spa;
      }
    }
  }
  if (best_count <= current) {
    REXLOG_INFO("[achievements] {} achievements from the executable; no installed pack adds any", current);
    return;
  }

  auto table = std::make_shared<const std::vector<uint8_t>>(std::move(best));
  const rex::system::util::XdbfGameData db(table->data(), table->size());
  const auto language =
      db.GetExistingLanguage(static_cast<rex::system::XLanguage>(REXCVAR_GET(user_language)));
  std::vector<rex::system::AchievementInfo> achievements;
  uint32_t total = 0;
  for (const auto& entry : db.GetAchievements()) {
    rex::system::AchievementInfo info;
    info.id = entry.id;
    info.label = db.GetStringTableEntry(language, entry.label_id);
    info.description = db.GetStringTableEntry(language, entry.description_id);
    info.unachieved_description = db.GetStringTableEntry(language, entry.unachieved_id);
    info.image_id = entry.image_id;
    info.gamerscore = entry.gamerscore;
    info.flags = entry.flags;
    total += info.gamerscore;
    achievements.push_back(std::move(info));
  }
  kernel->SetLoadedAchievements(std::move(achievements));
  {
    std::lock_guard lock(g_mutex);
    g_table = std::move(table);
  }
  REXLOG_INFO("[achievements] {} achievements ({} G) from the installed pack's table {} (the executable "
              "has {})",
              best_count, total, fm4::PathText(best_path), current);
}

std::shared_ptr<const std::vector<uint8_t>> Table() {
  std::lock_guard lock(g_mutex);
  return g_table;
}

}  // namespace fm4::dlc_achievements
