// FM4ever Setup: the record of the converted packages' revisions (see ports_record.h).
#include "fm4setup/ports_record.h"

#include <cctype>
#include <cmath>
#include <fstream>
#include <mutex>
#include <sstream>

#include "durable_file.h"
#include "fm4setup/json.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::mutex& RecordMutex() {
  static std::mutex mu;
  return mu;
}

}  // namespace

int PortsRecord::Rev(const std::string& package) const {
  const auto it = revs.find(Lower(package));
  return it == revs.end() ? 1 : it->second;
}

int PortsRecord::OwnSound(const std::string& package) const {
  const auto it = own_sound.find(Lower(package));
  return it == own_sound.end() ? -1 : it->second ? 1 : 0;
}

int PortsRecord::TitleUpdate(const std::string& package) const {
  const auto it = title_update.find(Lower(package));
  return it == title_update.end() ? -1 : it->second ? 1 : 0;
}

fs::path PortsRecordPath(const Layout& layout) { return layout.paths.user / "fm4_ports.json"; }

PortsRecord LoadPortsRecord(const fs::path& path) {
  PortsRecord r;
  std::ifstream f(LongPath(path), std::ios::binary);
  if (!f) return r;
  std::stringstream text;
  text << f.rdbuf();
  JsonValue v;
  if (!ParseJson(text.str(), v, nullptr) || !v.IsObject()) return r;
  const JsonValue* packages = v.Find("packages");
  if (!packages || !packages->IsObject()) return r;
  for (const auto& [name, rev] : packages->object) {
    // a whole number from 1; anything else is not a record (that package counts as rev 1)
    if (!rev.IsNumber() || rev.number < 1 || rev.number > 1e6 || std::floor(rev.number) != rev.number) continue;
    r.revs[Lower(name)] = int(rev.number);
  }
  // the engine sounds: "own" or "donor"; anything else is no record
  if (const JsonValue* sounds = v.Find("engine_sound"); sounds && sounds->IsObject()) {
    for (const auto& [name, sound] : sounds->object) {
      if (sound.IsString() && (sound.string == "own" || sound.string == "donor")) r.own_sound[Lower(name)] = sound.string == "own";
    }
  }
  // its game's title update at the conversion: "with" or "without"; anything else is no record
  if (const JsonValue* tus = v.Find("title_update"); tus && tus->IsObject()) {
    for (const auto& [name, tu] : tus->object) {
      if (tu.IsString() && (tu.string == "with" || tu.string == "without")) r.title_update[Lower(name)] = tu.string == "with";
    }
  }
  return r;
}

bool SavePortsRecord(const fs::path& path, const PortsRecord& record, std::string* error) {
  std::string text =
      "{\n \"about\": \"FM4ever Setup: the revision of each converted package it installed (package name -> rev). A package "
      "with no entry counts as revision 1.\",\n \"packages\": {";
  // package names are hex digits (the content store's folder names): nothing to escape; anything else is left out
  auto plain = [](const std::string& name) {
    bool ok = !name.empty();
    for (char c : name) ok = ok && std::isalnum(static_cast<unsigned char>(c));
    return ok;
  };
  bool first = true;
  for (const auto& [name, rev] : record.revs) {
    if (!plain(name)) continue;
    text += std::string(first ? "\n" : ",\n") + "  \"" + name + "\": " + std::to_string(rev);
    first = false;
  }
  text += first ? "}" : "\n }";
  // the engine sounds of the cars that get their own: written only when there are any, so a record
  // without them reads as before
  first = true;
  for (const auto& [name, own] : record.own_sound) {
    if (!plain(name)) continue;
    text += std::string(first ? ",\n \"engine_sound\": {\n" : ",\n") + "  \"" + name + "\": \"" + (own ? "own" : "donor") +
            "\"";
    first = false;
  }
  if (!first) text += "\n }";
  // the cars converted with or without their game's title update: only when there are any, as the sounds
  first = true;
  for (const auto& [name, with] : record.title_update) {
    if (!plain(name)) continue;
    text += std::string(first ? ",\n \"title_update\": {\n" : ",\n") + "  \"" + name + "\": \"" + (with ? "with" : "without") +
            "\"";
    first = false;
  }
  text += first ? "\n}\n" : "\n }\n}\n";
  std::error_code ec;
  fs::create_directories(LongPath(path.parent_path()), ec);
  fs::path tmp = path;
  tmp += ".new";
  {
    DurableFile f;
    if (!f.Open(tmp) || !f.Write(text.data(), text.size()) || !f.Finish()) {
      if (error) *error = "writing " + PathToUtf8(tmp) + " failed";
      fs::remove(LongPath(tmp), ec);
      return false;
    }
  }
  fs::rename(LongPath(tmp), LongPath(path), ec);
  if (ec) {
    if (error) *error = "replacing " + PathToUtf8(path) + ": " + ec.message();
    fs::remove(LongPath(tmp), ec);
    return false;
  }
  return true;
}

bool RecordInstalled(const fs::path& path, const std::map<std::string, int>& installed, std::string* error) {
  return RecordInstalled(path, installed, {}, error);
}

bool RecordInstalled(const fs::path& path, const std::map<std::string, int>& installed,
                     const std::map<std::string, bool>& own_sound, std::string* error) {
  return RecordInstalled(path, installed, own_sound, {}, error);
}

bool RecordInstalled(const fs::path& path, const std::map<std::string, int>& installed,
                     const std::map<std::string, bool>& own_sound, const std::map<std::string, bool>& title_update,
                     std::string* error) {
  if (installed.empty()) return true;
  std::lock_guard<std::mutex> lock(RecordMutex());
  PortsRecord r = LoadPortsRecord(path);
  for (const auto& [name, rev] : installed) r.revs[Lower(name)] = rev < 1 ? 1 : rev;
  // only the packages installed now: a sound named for one that didn't go in is not recorded
  for (const auto& [name, own] : own_sound) {
    if (installed.count(name)) r.own_sound[Lower(name)] = own;
  }
  for (const auto& [name, with] : title_update) {
    if (installed.count(name)) r.title_update[Lower(name)] = with;
  }
  return SavePortsRecord(path, r, error);
}

bool ForgetInstalled(const fs::path& path, const std::set<std::string>& packages, std::string* error) {
  if (packages.empty()) return true;
  std::lock_guard<std::mutex> lock(RecordMutex());
  PortsRecord r = LoadPortsRecord(path);
  size_t dropped = 0;
  for (const std::string& p : packages) {
    dropped += r.revs.erase(Lower(p)) + r.own_sound.erase(Lower(p)) + r.title_update.erase(Lower(p));
  }
  return dropped == 0 || SavePortsRecord(path, r, error);
}

}  // namespace fm4setup
