// FM4ever Setup (Linux, Windows): FM4ever as a non-Steam shortcut (see steam_shortcuts.h).
#include "fm4setup/steam_shortcuts.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <map>
#include <thread>

#include "fm4setup/install_layout.h"
#include "fm4setup/process.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

bool SameKey(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  }
  return true;
}

std::string Le32(uint32_t v) {
  std::string s(4, '\0');
  for (int i = 0; i < 4; ++i) s[size_t(i)] = char((v >> (8 * i)) & 0xFF);
  return s;
}

// One map's entries up to its 0x08.
bool ParseEntries(const uint8_t*& p, const uint8_t* end, std::vector<VdfNode>& out, int depth, std::string* error) {
  if (depth > 64) {
    *error = "nested too deep";
    return false;
  }
  for (;;) {
    if (p >= end) {
      *error = "the file ends inside a map";
      return false;
    }
    const uint8_t t = *p++;
    if (t == uint8_t(VdfType::kEnd)) return true;
    VdfNode n;
    n.type = VdfType(t);
    const uint8_t* k = p;
    while (p < end && *p) ++p;
    if (p >= end) {
      *error = "a key without its end";
      return false;
    }
    n.key.assign(reinterpret_cast<const char*>(k), size_t(p - k));
    ++p;
    auto fixed = [&](size_t size) {
      if (size_t(end - p) < size) return false;
      n.raw.assign(reinterpret_cast<const char*>(p), size);
      p += size;
      return true;
    };
    bool ok = true;
    switch (n.type) {
      case VdfType::kMap:
        ok = ParseEntries(p, end, n.children, depth + 1, error);
        if (!ok) return false;
        break;
      case VdfType::kString: {
        const uint8_t* s = p;
        while (p < end && *p) ++p;
        if (p >= end) {
          *error = "a string without its end (" + n.key + ")";
          return false;
        }
        n.raw.assign(reinterpret_cast<const char*>(s), size_t(p - s));
        ++p;
        break;
      }
      case VdfType::kWideString: {
        const uint8_t* s = p;
        while (end - p >= 2 && (p[0] || p[1])) p += 2;
        if (end - p < 2) {
          *error = "a wide string without its end (" + n.key + ")";
          return false;
        }
        n.raw.assign(reinterpret_cast<const char*>(s), size_t(p - s));
        p += 2;
        break;
      }
      case VdfType::kInt32:
      case VdfType::kFloat32:
      case VdfType::kPointer:
      case VdfType::kColor:
        ok = fixed(4);
        break;
      case VdfType::kUint64:
      case VdfType::kInt64:
        ok = fixed(8);
        break;
      default:
        *error = "an unknown value type " + std::to_string(int(t)) + " (" + n.key + ")";
        return false;
    }
    if (!ok) {
      *error = "a number cut short (" + n.key + ")";
      return false;
    }
    out.push_back(std::move(n));
  }
}

void WriteEntries(const std::vector<VdfNode>& entries, std::vector<uint8_t>& out) {
  for (const VdfNode& n : entries) {
    out.push_back(uint8_t(n.type));
    out.insert(out.end(), n.key.begin(), n.key.end());
    out.push_back(0);
    if (n.type == VdfType::kMap) {
      WriteEntries(n.children, out);
      out.push_back(uint8_t(VdfType::kEnd));
      continue;
    }
    out.insert(out.end(), n.raw.begin(), n.raw.end());
    if (n.type == VdfType::kString) out.push_back(0);
    if (n.type == VdfType::kWideString) {
      out.push_back(0);
      out.push_back(0);
    }
  }
}

VdfNode* ShortcutsMap(VdfNode& root, bool make) {
  if (VdfNode* s = root.Child("shortcuts"); s && s->type == VdfType::kMap) return s;
  if (!make) return nullptr;
  root.children.push_back(VdfNode::Map("shortcuts"));
  return &root.children.back();
}

const VdfNode* ShortcutsMap(const VdfNode& root) {
  const VdfNode* s = root.Child("shortcuts");
  return s && s->type == VdfType::kMap ? s : nullptr;
}

// A path made plain for comparing: Windows: backslashes, without \\?\, lower case (its file names ignore case, and
// Steam keeps what was typed or what the registry says, "c:/program files (x86)/steam").
fs::path Plain(const fs::path& p) {
#ifdef _WIN32
  std::wstring s = PathFromUtf8(DisplayPath(p)).make_preferred().wstring();
  for (wchar_t& c : s) c = wchar_t(std::towlower(c));
  return fs::path(s).lexically_normal();
#else
  return p.lexically_normal();
#endif
}

// Whether path lies inside folder (both made plain first).
bool Inside(const fs::path& path, const fs::path& folder) {
  if (path.empty() || folder.empty()) return false;
  const fs::path rel = Plain(path).lexically_relative(Plain(folder));
  if (rel.empty() || rel == ".") return false;
  return *rel.begin() != "..";
}

void SetString(VdfNode& entry, std::string_view key, const std::string& value) {
  if (VdfNode* n = entry.Child(key); n && n->type == VdfType::kString) {
    n->raw = value;
    return;
  }
  entry.children.push_back(VdfNode::String(std::string(key), value));
}

}  // namespace

// ---- VdfNode

const VdfNode* VdfNode::Child(std::string_view k) const {
  for (const VdfNode& c : children) {
    if (SameKey(c.key, k)) return &c;
  }
  return nullptr;
}

VdfNode* VdfNode::Child(std::string_view k) {
  for (VdfNode& c : children) {
    if (SameKey(c.key, k)) return &c;
  }
  return nullptr;
}

std::string VdfNode::Str(std::string_view k) const {
  const VdfNode* c = Child(k);
  return c && c->type == VdfType::kString ? c->raw : std::string();
}

uint32_t VdfNode::U32(std::string_view k) const {
  const VdfNode* c = Child(k);
  if (!c || c->type != VdfType::kInt32 || c->raw.size() != 4) return 0;
  uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | static_cast<unsigned char>(c->raw[size_t(i)]);
  return v;
}

VdfNode VdfNode::String(std::string k, std::string value) {
  VdfNode n;
  n.type = VdfType::kString;
  n.key = std::move(k);
  n.raw = std::move(value);
  return n;
}

VdfNode VdfNode::Int32(std::string k, uint32_t value) {
  VdfNode n;
  n.type = VdfType::kInt32;
  n.key = std::move(k);
  n.raw = Le32(value);
  return n;
}

VdfNode VdfNode::Map(std::string k) {
  VdfNode n;
  n.type = VdfType::kMap;
  n.key = std::move(k);
  return n;
}

bool ParseBinaryVdf(const std::vector<uint8_t>& bytes, VdfNode* root, std::string* error) {
  std::string e;
  if (!error) error = &e;
  *root = VdfNode{};
  if (bytes.empty()) return true;
  const uint8_t* p = bytes.data();
  const uint8_t* end = p + bytes.size();
  if (!ParseEntries(p, end, root->children, 0, error)) return false;
  // Anything after the root's end is kept as it was (Steam writes nothing there).
  root->raw.assign(reinterpret_cast<const char*>(p), size_t(end - p));
  return true;
}

std::vector<uint8_t> WriteBinaryVdf(const VdfNode& root) {
  std::vector<uint8_t> out;
  WriteEntries(root.children, out);
  out.push_back(uint8_t(VdfType::kEnd));
  out.insert(out.end(), root.raw.begin(), root.raw.end());
  return out;
}

// ---- shortcuts

uint32_t Crc32(const void* data, size_t size) {
  static uint32_t table[256];
  static const bool made = [] {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
    return true;
  }();
  (void)made;
  uint32_t crc = 0xFFFFFFFFu;
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

uint32_t ShortcutAppId(const std::string& exe_quoted, const std::string& name) {
  const std::string key = exe_quoted + name;
  return Crc32(key.data(), key.size()) | 0x80000000u;
}

namespace {
// A path as Steam's fields hold it. Windows: as Steam's own "Add a Non-Steam Game" writes it,
// C:\Games\FM4ever\FM4ever.exe (backslashes, no \\?\).
std::string SteamPathText(const fs::path& p) {
#ifdef _WIN32
  return PathToUtf8(PathFromUtf8(DisplayPath(p)).make_preferred());
#else
  return PathToUtf8(p);
#endif
}
}  // namespace

std::string SteamQuoted(const fs::path& p) { return "\"" + SteamPathText(p) + "\""; }

namespace {
// StartDir. Windows: as Steam writes it, with the folder's last backslash ("C:\Games\FM4ever\").
std::string SteamQuotedFolder(const fs::path& p) {
#ifdef _WIN32
  std::string s = SteamPathText(p);
  if (!s.empty() && s.back() != '\\') s += '\\';
  return "\"" + s + "\"";
#else
  return SteamQuoted(p);
#endif
}
}  // namespace

ShortcutSpec FM4everShortcut(const fs::path& program_dir) {
  ShortcutSpec spec;
  spec.exe = program_dir / kGameExeName;
  spec.start_dir = program_dir;
#ifdef _WIN32
  spec.icon = spec.exe;  // FM4ever.exe carries the FM4ever icon
#else
  std::error_code ec;
  const fs::path icon = program_dir / "art" / "linux" / "fm4ever.png";
  if (fs::is_regular_file(icon, ec)) spec.icon = icon;
#endif
  return spec;
}

fs::path SteamArtFolder(const fs::path& program_dir) {
#ifdef _WIN32
  return program_dir / "art" / "steam";
#else
  return program_dir / "art" / "linux" / "steam";
#endif
}

fs::path SteamUnquoted(const std::string& s) {
  size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos) return {};
  if (s[a] == '"') {
    const size_t b = s.find('"', a + 1);
    return PathFromUtf8(s.substr(a + 1, (b == std::string::npos ? s.size() : b) - a - 1));
  }
  size_t b = s.find_last_not_of(" \t");
  return PathFromUtf8(s.substr(a, b - a + 1));
}

size_t ShortcutCount(const VdfNode& root) {
  const VdfNode* s = ShortcutsMap(root);
  return s ? s->children.size() : 0;
}

const VdfNode* ShortcutEntry(const VdfNode& root, size_t index) {
  const VdfNode* s = ShortcutsMap(root);
  if (!s || index >= s->children.size()) return nullptr;
  return &s->children[index];
}

uint32_t ShortcutEntryAppId(const VdfNode& entry) {
  if (const VdfNode* id = entry.Child("appid"); id && id->type == VdfType::kInt32) return entry.U32("appid");
  return ShortcutAppId(entry.Str("exe"), entry.Str("AppName"));
}

ShortcutMatch MatchShortcuts(const VdfNode& root, const fs::path& install_dir, const std::string& name,
                             const std::function<bool(const fs::path&)>& exists) {
  ShortcutMatch m;
  const VdfNode* s = ShortcutsMap(root);
  if (!s) return m;
  for (size_t i = 0; i < s->children.size(); ++i) {
    const VdfNode& e = s->children[i];
    if (e.type != VdfType::kMap) continue;
    const fs::path exe = SteamUnquoted(e.Str("exe"));
    if (Inside(exe, install_dir)) {
      m.into_install.push_back(i);
    } else if (SameKey(e.Str("AppName"), name) && !exe.empty() && !exists(exe)) {
      m.dead_named.push_back(i);
    }
  }
  return m;
}

uint32_t AddShortcut(VdfNode& root, const ShortcutSpec& spec) {
  VdfNode* s = ShortcutsMap(root, true);
  long next = 0;
  for (const VdfNode& e : s->children) {
    char* endp = nullptr;
    const long k = std::strtol(e.key.c_str(), &endp, 10);
    if (endp && !*endp && !e.key.empty()) next = std::max(next, k + 1);
  }
  next = std::max(next, long(s->children.size()));
  const std::string exe = SteamQuoted(spec.exe);
  const uint32_t appid = ShortcutAppId(exe, spec.name);
  VdfNode e = VdfNode::Map(std::to_string(next));
  // The fields and their order as Steam writes a shortcut.
  e.children.push_back(VdfNode::Int32("appid", appid));
  e.children.push_back(VdfNode::String("AppName", spec.name));
  e.children.push_back(VdfNode::String("Exe", exe));
  e.children.push_back(VdfNode::String("StartDir", SteamQuotedFolder(spec.start_dir)));
  e.children.push_back(VdfNode::String("icon", spec.icon.empty() ? std::string() : SteamPathText(spec.icon)));
  e.children.push_back(VdfNode::String("ShortcutPath", ""));
  e.children.push_back(VdfNode::String("LaunchOptions", ""));
  e.children.push_back(VdfNode::Int32("IsHidden", 0));
  e.children.push_back(VdfNode::Int32("AllowDesktopConfig", 1));
  e.children.push_back(VdfNode::Int32("AllowOverlay", 1));
  e.children.push_back(VdfNode::Int32("OpenVR", 0));
  e.children.push_back(VdfNode::Int32("Devkit", 0));
  e.children.push_back(VdfNode::String("DevkitGameID", ""));
  e.children.push_back(VdfNode::Int32("DevkitOverrideAppID", 0));
  e.children.push_back(VdfNode::Int32("LastPlayTime", 0));
  e.children.push_back(VdfNode::String("FlatpakAppID", ""));
  e.children.push_back(VdfNode::Map("tags"));
  s->children.push_back(std::move(e));
  return appid;
}

uint32_t RetargetShortcut(VdfNode& root, size_t index, const ShortcutSpec& spec) {
  VdfNode* s = ShortcutsMap(root, false);
  if (!s || index >= s->children.size()) return 0;
  VdfNode& e = s->children[index];
  SetString(e, "Exe", SteamQuoted(spec.exe));
  SetString(e, "StartDir", SteamQuotedFolder(spec.start_dir));
  if (!spec.icon.empty()) SetString(e, "icon", SteamPathText(spec.icon));
  return ShortcutEntryAppId(e);
}

size_t RemoveShortcuts(VdfNode& root, std::vector<size_t> indices) {
  VdfNode* s = ShortcutsMap(root, false);
  if (!s) return 0;
  std::sort(indices.begin(), indices.end());
  indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
  size_t removed = 0;
  for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
    if (*it < s->children.size()) {
      s->children.erase(s->children.begin() + long(*it));
      ++removed;
    }
  }
  return removed;
}

// ---- loginusers.vdf

uint32_t MostRecentSteamAccount(const std::string& text) {
  // Tokens: quoted strings (with \ escapes), { and }.
  std::vector<std::string> tok;
  std::vector<char> kind;  // 's' string, '{', '}'
  for (size_t i = 0; i < text.size();) {
    const char c = text[i];
    if (c == '"') {
      std::string s;
      ++i;
      while (i < text.size() && text[i] != '"') {
        if (text[i] == '\\' && i + 1 < text.size()) ++i;
        s += text[i++];
      }
      ++i;
      tok.push_back(std::move(s));
      kind.push_back('s');
    } else if (c == '{' || c == '}') {
      tok.emplace_back(1, c);
      kind.push_back(c);
      ++i;
    } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
      while (i < text.size() && text[i] != '\n') ++i;
    } else {
      ++i;
    }
  }
  // users { <id64> { key value ... } ... }
  struct User {
    uint64_t id = 0;
    bool recent = false;
    uint64_t stamp = 0;
  };
  std::vector<User> users;
  int depth = 0;
  User* cur = nullptr;
  for (size_t i = 0; i < tok.size(); ++i) {
    if (kind[i] == '{') {
      ++depth;
      continue;
    }
    if (kind[i] == '}') {
      if (depth == 2) cur = nullptr;
      --depth;
      continue;
    }
    if (depth == 1 && i + 1 < tok.size() && kind[i + 1] == '{') {
      users.push_back({std::strtoull(tok[i].c_str(), nullptr, 10), false, 0});
      cur = &users.back();
      continue;
    }
    if (depth == 2 && cur && i + 1 < tok.size() && kind[i + 1] == 's') {
      if (SameKey(tok[i], "MostRecent")) cur->recent = tok[i + 1] == "1";
      if (SameKey(tok[i], "Timestamp")) cur->stamp = std::strtoull(tok[i + 1].c_str(), nullptr, 10);
      ++i;
    }
  }
  const User* best = nullptr;
  for (const User& u : users) {
    if (!u.id) continue;
    if (!best || (u.recent && !best->recent) || (u.recent == best->recent && u.stamp > best->stamp)) best = &u;
  }
  if (!best) return 0;
  return uint32_t(best->id & 0xFFFFFFFFull);  // the account id: SteamID64 - 76561197960265728
}

// ---- artwork

namespace {
struct GridName {
  const char* file;    // in SteamArtFolder
  const char* suffix;  // after the appid in config/grid/
};
constexpr GridName kGridNames[] = {
    {"portrait.png", "p.png"}, {"wide.png", ".png"}, {"hero.png", "_hero.png"}, {"logo.png", "_logo.png"}};
}  // namespace

std::vector<GridCopy> GridArtPlan(const fs::path& art_dir, const fs::path& grid_dir, uint32_t appid) {
  std::vector<GridCopy> out;
  std::error_code ec;
  for (const GridName& g : kGridNames) {
    const fs::path from = art_dir / g.file;
    const fs::path to = grid_dir / (std::to_string(appid) + g.suffix);
    if (fs::is_regular_file(from, ec) && !fs::exists(to, ec)) out.push_back({from, to});
  }
  return out;
}

std::vector<fs::path> GridArtFiles(const fs::path& grid_dir, uint32_t appid) {
  std::vector<fs::path> out;
  for (const GridName& g : kGridNames) out.push_back(grid_dir / (std::to_string(appid) + g.suffix));
  return out;
}

// ---- Steam's folders and the step

namespace {

bool ReadFile(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

fs::path SteamRoot(const fs::path& home) { return FindSteamRoot(home); }

bool WriteBytesAtomically(const fs::path& file, const std::vector<uint8_t>& bytes, std::string* error) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  const fs::path tmp = file.parent_path() / (PathToUtf8(file.filename()) + ".fm4ever-new");
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!f) {
      *error = "can't write " + PathToUtf8(tmp);
      return false;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) {
    *error = "can't replace " + PathToUtf8(file) + ": " + ec.message();
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

void CopyGridArt(const std::vector<GridCopy>& plan) {
  std::error_code ec;
  for (const GridCopy& g : plan) {
    fs::create_directories(g.to.parent_path(), ec);
    fs::copy_file(g.from, g.to, fs::copy_options::skip_existing, ec);
  }
}

#ifndef _WIN32
// Runs a program on its own (a new session, no terminal, output dropped), not waited for: Steam outlives setup.
bool RunDetached(const std::vector<std::string>& args) {
  std::vector<std::string> copy = args;
  std::vector<char*> argv;
  for (std::string& a : copy) argv.push_back(a.data());
  argv.push_back(nullptr);
  const pid_t pid = fork();
  if (pid < 0) return false;
  if (pid == 0) {
    setsid();
    if (fork() != 0) _exit(0);  // the grandchild runs it; nothing here waits for it
    const int nul = open("/dev/null", O_RDWR);
    if (nul >= 0) {
      dup2(nul, 0);
      dup2(nul, 1);
      dup2(nul, 2);
    }
    // What a Steam-started process carries would follow Steam's own start.
    unsetenv("LD_PRELOAD");
    execvp(argv[0], argv.data());
    _exit(127);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  return true;
}

std::string SteamProgram(const fs::path& root) {
  // SteamOS and the distributions' packages: steam on PATH; else the Steam folder's own script.
  if (const char* path = std::getenv("PATH")) {
    std::string s = path;
    for (size_t at = 0; at <= s.size();) {
      const size_t end = std::min(s.find(':', at), s.size());
      const fs::path c = fs::path(s.substr(at, end - at)) / "steam";
      if (end > at && access(c.c_str(), X_OK) == 0) return c.string();
      at = end + 1;
    }
  }
  return (root / "steam.sh").string();
}

#else
// A registry string value (read only; nothing here writes the registry). Empty when there is none.
std::wstring RegString(HKEY hive, const wchar_t* key, const wchar_t* value) {
  DWORD size = 0;
  if (RegGetValueW(hive, key, value, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) return {};
  if (size < sizeof(wchar_t)) return {};
  std::wstring s(size / sizeof(wchar_t), L'\0');
  if (RegGetValueW(hive, key, value, RRF_RT_REG_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS) return {};
  s.resize(std::wcslen(s.c_str()));
  return s;
}

// Runs a program on its own (no console, no handles of setup's, out of setup's job where Windows allows), not waited
// for: Steam outlives setup.
bool RunDetached(const fs::path& exe, const std::wstring& args) {
  std::wstring cmd = L"\"" + exe.wstring() + L"\"" + (args.empty() ? std::wstring() : L" " + args);
  const std::wstring dir = exe.parent_path().wstring();
  for (const DWORD extra : {DWORD(CREATE_BREAKAWAY_FROM_JOB), DWORD(0)}) {
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                       DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | extra, nullptr, dir.c_str(), &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
      return true;
    }
  }
  return false;
}
#endif

bool RealSteamRunning() {
#ifdef _WIN32
  return AnyProcessNamed("steam.exe");
#else
  return AnyProcessNamed("steam");
#endif
}

// Asks Steam to exit (steam -shutdown: it writes its files and closes) and waits up to 60 s for it to be gone.
bool RealCloseSteam(const fs::path& root, std::string* detail) {
#ifdef _WIN32
  const fs::path exe = root / "steam.exe";
  if (!RunDetached(exe, L"-shutdown")) {
    *detail = "couldn't run " + PathToUtf8(exe) + " -shutdown";
    return false;
  }
#else
  if (!RunDetached({SteamProgram(root), "-shutdown"})) {
    *detail = "couldn't run steam -shutdown";
    return false;
  }
#endif
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (RealSteamRunning()) {
    if (std::chrono::steady_clock::now() > until) {
      *detail = "Steam still running 60 s after steam -shutdown";
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));  // its last files closed
  return true;
}

void RealStartSteam(const fs::path& root) {
#ifdef _WIN32
  RunDetached(root / "steam.exe", {});
#else
  RunDetached({SteamProgram(root)});
#endif
}

SteamProcessHooks& Hooks() {
  static SteamProcessHooks hooks;
  return hooks;
}

bool SteamRunning() { return Hooks().running ? Hooks().running() : RealSteamRunning(); }
bool CloseSteam(const fs::path& root, std::string* detail) {
  return Hooks().close ? Hooks().close(root, detail) : RealCloseSteam(root, detail);
}
void StartSteam(const fs::path& root) {
  if (Hooks().start) {
    Hooks().start(root);
  } else {
    RealStartSteam(root);
  }
}

// Steam must be closed for a write: closes it when allowed. kAdded here means "closed (or wasn't running)".
SteamResult MakeWritable(const fs::path& root, bool close_steam, bool* was_running,
                         const std::function<void(const std::string&)>& phase) {
  *was_running = false;
  if (!SteamRunning()) return {SteamResult::Kind::kAdded, {}};
  if (SteamGameMode()) return {SteamResult::Kind::kGameMode, "Steam runs as the session"};
  if (StartedBySteam()) return {SteamResult::Kind::kFromSteam, "setup was started by Steam"};
  if (!close_steam) return {SteamResult::Kind::kNeedsClose, {}};
  if (phase) phase("Closing Steam\xE2\x80\xA6");
  std::string detail;
  if (!CloseSteam(root, &detail)) return {SteamResult::Kind::kNotClosed, detail};
  *was_running = true;
  return {SteamResult::Kind::kAdded, {}};
}

}  // namespace

void SetSteamProcessHooksForTests(SteamProcessHooks hooks) { Hooks() = std::move(hooks); }

fs::path FindSteamRoot(const fs::path& home) {
  std::error_code ec;
#ifdef _WIN32
  if (!home.empty()) return fs::is_directory(home, ec) ? home : fs::path();
  std::vector<fs::path> candidates;
  if (const std::wstring s = RegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"); !s.empty()) {
    candidates.push_back(fs::path(s).make_preferred());
  }
  if (const std::wstring s = RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
      !s.empty()) {
    candidates.push_back(fs::path(s).make_preferred());
  }
  wchar_t pf[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(L"ProgramFiles(x86)", pf, MAX_PATH);
  const fs::path program_files = n && n < MAX_PATH ? fs::path(std::wstring(pf, n)) : fs::path(L"C:\\Program Files (x86)");
  candidates.push_back(program_files / "Steam");
  for (const fs::path& c : candidates) {
    if (fs::is_regular_file(c / "steam.exe", ec) || fs::is_regular_file(c / "config" / "loginusers.vdf", ec)) {
      return c.lexically_normal();
    }
  }
  return {};
#else
  // ~/.steam/steam (a link SteamOS and Valve's package make), else where it points.
  for (const fs::path& c : {home / ".steam" / "steam", home / ".local" / "share" / "Steam", home / ".steam" / "root"}) {
    if (fs::is_regular_file(c / "config" / "loginusers.vdf", ec)) return c;
  }
  return {};
#endif
}

bool SteamGameMode() {
#ifdef _WIN32
  return false;  // Big Picture is a window of Steam's, which closes and starts again like any other
#else
  const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  if (desktop && SameKey(desktop, "gamescope")) return true;
  const char* gs = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
  return gs && *gs;
#endif
}

bool StartedBySteam() {
  const char* id = std::getenv("SteamGameId");
  const char* app = std::getenv("SteamAppId");
  return (id && *id) || (app && *app);
}

fs::path SteamShortcutsFile(const fs::path& home, SteamResult::Kind* why) {
  const fs::path root = SteamRoot(home);
  if (root.empty()) {
    if (why) *why = SteamResult::Kind::kNoSteam;
    return {};
  }
  std::vector<uint8_t> text;
  ReadFile(root / "config" / "loginusers.vdf", &text);
  const uint32_t account = MostRecentSteamAccount(std::string(text.begin(), text.end()));
  if (!account) {
    if (why) *why = SteamResult::Kind::kNoUser;
    return {};
  }
  return root / "userdata" / std::to_string(account) / "config" / "shortcuts.vdf";
}

SteamResult AddToSteam(const ShortcutSpec& spec, const fs::path& art_dir, const fs::path& home, bool close_steam,
                       const std::function<void(const std::string&)>& phase) {
  SteamResult::Kind why = SteamResult::Kind::kNoSteam;
  const fs::path file = SteamShortcutsFile(home, &why);
  const fs::path root = SteamRoot(home);
  if (file.empty()) return {why, "no Steam user under " + PathToUtf8(root.empty() ? home : root)};
  const fs::path grid = file.parent_path() / "grid";
  const fs::path install = spec.start_dir;
  auto exists = [](const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
  };
  auto load = [&](VdfNode* vdf, std::string* error) {
    std::vector<uint8_t> bytes;
    std::error_code ec;
    if (fs::exists(file, ec) && !ReadFile(file, &bytes)) {
      *error = "can't read " + PathToUtf8(file);
      return false;
    }
    if (!ParseBinaryVdf(bytes, vdf, error)) {
      *error = PathToUtf8(file) + ": " + *error;
      return false;
    }
    return true;
  };
  VdfNode vdf;
  std::string error;
  if (!load(&vdf, &error)) return {SteamResult::Kind::kFailed, error};
  ShortcutMatch m = MatchShortcuts(vdf, install, spec.name, exists);
  if (!m.into_install.empty()) {
    const uint32_t appid = ShortcutEntryAppId(*ShortcutEntry(vdf, m.into_install[0]));
    CopyGridArt(GridArtPlan(art_dir, grid, appid));
    return {SteamResult::Kind::kAlready, "shortcut " + std::to_string(appid) + " in " + PathToUtf8(file)};
  }
  bool was_running = false;
  SteamResult closed = MakeWritable(root, close_steam, &was_running, phase);
  if (closed.kind != SteamResult::Kind::kAdded) return closed;
  // Steam wrote the file as it exited: read it again.
  if (!load(&vdf, &error)) {
    if (was_running) StartSteam(root);
    return {SteamResult::Kind::kFailed, error};
  }
  m = MatchShortcuts(vdf, install, spec.name, exists);
  SteamResult r{SteamResult::Kind::kAdded, {}};
  uint32_t appid = 0;
  if (!m.into_install.empty()) {
    appid = ShortcutEntryAppId(*ShortcutEntry(vdf, m.into_install[0]));
    r.kind = SteamResult::Kind::kAlready;
  } else {
    appid = !m.dead_named.empty() ? RetargetShortcut(vdf, m.dead_named[0], spec) : AddShortcut(vdf, spec);
    std::error_code ec;
    if (fs::exists(file, ec)) fs::copy_file(file, file.parent_path() / "shortcuts.vdf.fm4ever-backup",
                                            fs::copy_options::overwrite_existing, ec);
    if (!WriteBytesAtomically(file, WriteBinaryVdf(vdf), &error)) {
      if (was_running) StartSteam(root);
      return {SteamResult::Kind::kFailed, error};
    }
  }
  CopyGridArt(GridArtPlan(art_dir, grid, appid));
  r.detail = std::string(m.dead_named.empty() ? "added" : "pointed again") + " shortcut " + std::to_string(appid) +
             " in " + PathToUtf8(file);
  if (was_running) StartSteam(root);
  return r;
}

SteamResult RemoveFromSteam(const fs::path& install_dir, const fs::path& home, bool close_steam,
                            const std::function<void(const std::string&)>& phase) {
  SteamResult::Kind why = SteamResult::Kind::kNoSteam;
  const fs::path file = SteamShortcutsFile(home, &why);
  if (file.empty()) return {SteamResult::Kind::kNothing, {}};
  const fs::path root = SteamRoot(home);
  auto exists = [](const fs::path&) { return true; };
  auto load = [&](VdfNode* vdf, std::string* error) {
    std::vector<uint8_t> bytes;
    std::error_code ec;
    if (!fs::exists(file, ec)) {
      *vdf = VdfNode{};
      return true;
    }
    if (!ReadFile(file, &bytes)) {
      *error = "can't read " + PathToUtf8(file);
      return false;
    }
    return ParseBinaryVdf(bytes, vdf, error);
  };
  VdfNode vdf;
  std::string error;
  if (!load(&vdf, &error)) return {SteamResult::Kind::kFailed, error};
  if (MatchShortcuts(vdf, install_dir, "", exists).into_install.empty()) return {SteamResult::Kind::kNothing, {}};
  bool was_running = false;
  SteamResult closed = MakeWritable(root, close_steam, &was_running, phase);
  if (closed.kind != SteamResult::Kind::kAdded) return closed;
  if (!load(&vdf, &error)) {
    if (was_running) StartSteam(root);
    return {SteamResult::Kind::kFailed, error};
  }
  const ShortcutMatch m = MatchShortcuts(vdf, install_dir, "", exists);
  // The artwork goes only with a shortcut setup made (its appid is setup's rule): one the player made keeps theirs.
  std::vector<fs::path> art;
  for (size_t i : m.into_install) {
    const VdfNode& e = *ShortcutEntry(vdf, i);
    const uint32_t appid = ShortcutEntryAppId(e);
    if (appid == ShortcutAppId(e.Str("exe"), e.Str("AppName"))) {
      for (const fs::path& f : GridArtFiles(file.parent_path() / "grid", appid)) art.push_back(f);
    }
  }
  const size_t n = RemoveShortcuts(vdf, m.into_install);
  if (n) {
    std::error_code ec;
    fs::copy_file(file, file.parent_path() / "shortcuts.vdf.fm4ever-backup", fs::copy_options::overwrite_existing, ec);
    if (!WriteBytesAtomically(file, WriteBinaryVdf(vdf), &error)) {
      if (was_running) StartSteam(root);
      return {SteamResult::Kind::kFailed, error};
    }
    for (const fs::path& f : art) fs::remove(f, ec);
  }
  if (was_running) StartSteam(root);
  return {n ? SteamResult::Kind::kRemoved : SteamResult::Kind::kNothing,
          std::to_string(n) + " shortcut(s) removed from " + PathToUtf8(file)};
}

bool SteamHasShortcut(const fs::path& install_dir, const fs::path& home) {
  const fs::path file = SteamShortcutsFile(home);
  if (file.empty()) return false;
  std::vector<uint8_t> bytes;
  if (!ReadFile(file, &bytes)) return false;
  VdfNode vdf;
  std::string error;
  if (!ParseBinaryVdf(bytes, &vdf, &error)) return false;
  return !MatchShortcuts(vdf, install_dir, "", [](const fs::path&) { return true; }).into_install.empty();
}

}  // namespace fm4setup
