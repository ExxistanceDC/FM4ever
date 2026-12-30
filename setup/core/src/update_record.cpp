// The newest version found, kept for the game (update_record.h).
#include "fm4setup/update_record.h"

#include <chrono>

#include "fm4setup/setup_notes.h"
#include "fm4setup/update_check.h"
#include "small_text_file.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr int kForm = 1;  // the files' form; another one is not read
constexpr int64_t kDay = 24 * 60 * 60;

bool IsVersion(std::string_view text) {
  return !text.empty() && text.front() >= '0' && text.front() <= '9' && ParseVersion(text, nullptr);
}

// A whole number of up to 18 digits.
bool Number(std::string_view text, int64_t* out) {
  if (text.empty() || text.size() > 18) return false;
  int64_t v = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  *out = v;
  return true;
}

}  // namespace

std::string FormatUpdateRecord(const UpdateRecord& record) {
  return "form=" + std::to_string(kForm) + "\nversion=" + record.version + "\nchecked=" + std::to_string(record.checked) + "\n";
}

bool ParseUpdateRecord(std::string_view text, int64_t now, UpdateRecord* out) {
  int64_t form = 0, checked = -1;
  std::string version;
  EachKeyLine(text, [&](std::string_view key, std::string_view value) {
    if (key == "form" && !Number(value, &form)) form = -1;
    if (key == "version") version = value;
    if (key == "checked" && !Number(value, &checked)) checked = -1;
  });
  if (form != kForm || !IsVersion(version) || checked < 0 || checked > now + kDay) return false;
  if (out) *out = {std::move(version), checked};
  return true;
}

bool SaveUpdateRecord(const fs::path& user, const UpdateRecord& record) {
  if (!IsVersion(record.version)) return false;
  return WriteSmallFile(user / kUpdateRecordFile, FormatUpdateRecord(record));
}

bool LoadUpdateRecord(const fs::path& user, int64_t now, UpdateRecord* out) {
  return ParseUpdateRecord(ReadSmallFile(user / kUpdateRecordFile), now, out);
}

bool SaveShownVersion(const fs::path& user, std::string_view version) {
  if (!IsVersion(version)) return false;
  return WriteSmallFile(user / kUpdateShownFile, "version=" + std::string(version) + "\n");
}

std::string LoadShownVersion(const fs::path& user) {
  std::string version;
  EachKeyLine(ReadSmallFile(user / kUpdateShownFile), [&](std::string_view key, std::string_view value) {
    if (key == "version") version = value;
  });
  return IsVersion(version) ? version : std::string();
}

UpdateChoice LoadUpdateChoice(const fs::path& user) {
  const SetupNotes notes = LoadSetupNotes(user);
  return {notes.update_check == SetupNotes::UpdateCheck::kOn, notes.update_dismissed};
}

std::string VersionToTell(const UpdateChoice& choice, const UpdateRecord& record, std::string_view current,
                          std::string_view shown) {
  const auto newer_than = [&](std::string_view other) {
    bool ok = false;
    return CompareVersions(record.version, other, &ok) > 0 && ok;
  };
  if (!choice.yes || !newer_than(current)) return {};
  if (!shown.empty() && !newer_than(shown)) return {};
  if (IsVersion(choice.hidden) && !newer_than(choice.hidden)) return {};
  return record.version;
}

int64_t SecondsNow() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace fm4setup