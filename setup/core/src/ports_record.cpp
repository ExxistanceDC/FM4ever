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
  return r;
}

bool SavePortsRecord(const fs::path& path, const PortsRecord& record, std::string* error) {
  std::string text =
      "{\n \"about\": \"FM4ever Setup: the revision of each converted package it installed (package name -> rev). A package "
      "with no entry counts as revision 1.\",\n \"packages\": {";
  bool first = true;
  for (const auto& [name, rev] : record.revs) {
    // package names are hex digits (the content store's folder names): nothing to escape; anything else is left out
    bool plain = !name.empty();
    for (char c : name) plain = plain && std::isalnum(static_cast<unsigned char>(c));
    if (!plain) continue;
    text += std::string(first ? "\n" : ",\n") + "  \"" + name + "\": " + std::to_string(rev);
    first = false;
  }
  text += first ? "}\n}\n" : "\n }\n}\n";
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
  if (installed.empty()) return true;
  std::lock_guard<std::mutex> lock(RecordMutex());
  PortsRecord r = LoadPortsRecord(path);
  for (const auto& [name, rev] : installed) r.revs[Lower(name)] = rev < 1 ? 1 : rev;
  return SavePortsRecord(path, r, error);
}

bool ForgetInstalled(const fs::path& path, const std::set<std::string>& packages, std::string* error) {
  if (packages.empty()) return true;
  std::lock_guard<std::mutex> lock(RecordMutex());
  PortsRecord r = LoadPortsRecord(path);
  size_t dropped = 0;
  for (const std::string& p : packages) dropped += r.revs.erase(Lower(p));
  return dropped == 0 || SavePortsRecord(path, r, error);
}

}  // namespace fm4setup
