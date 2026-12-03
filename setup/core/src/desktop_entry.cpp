// FM4ever Setup (Linux): the app menu's entries (see desktop_entry.h).
#include "fm4setup/desktop_entry.h"

#include <cstdlib>
#include <fstream>

#include "fm4setup/install_layout.h"

namespace fm4setup {

namespace fs = std::filesystem;

fs::path XdgDataHome() {
  if (const char* v = std::getenv("XDG_DATA_HOME"); v && *v) return PathFromUtf8(v);
  if (const char* v = std::getenv("HOME"); v && *v) return PathFromUtf8(v) / ".local" / "share";
  return {};
}

MenuEntryFiles MenuEntryPaths(const fs::path& data_home) {
  MenuEntryFiles f;
  f.game = data_home / "applications" / kGameDesktopFile;
  f.setup = data_home / "applications" / kSetupDesktopFile;
  f.icon = data_home / "icons" / "hicolor" / "256x256" / "apps" / (std::string(kIconName) + ".png");
  f.setup_icon = f.icon.parent_path() / (std::string(kSetupIconName) + ".png");
  return f;
}

std::string DesktopString(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '\n' || c == '\r') return {};
    if (c == '\\') out += "\\\\";
    else out += c;
  }
  return out;
}

std::string DesktopUnescape(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 == s.size()) {
      out += s[i];
      continue;
    }
    const char n = s[++i];
    out += n == 's' ? ' ' : n == 'n' ? '\n' : n == 't' ? '\t' : n == 'r' ? '\r' : n;
  }
  return out;
}

std::string DesktopExecArg(const std::string& path) {
  // The Exec key's own quoting first, then the string escapes (the specification: "to unambiguously represent a
  // literal backslash character in a quoted argument ... requires the use of four successive backslash characters").
  std::string quoted = "\"";
  for (char c : path) {
    if (c == '\n' || c == '\r') return {};
    if (c == '"' || c == '`' || c == '$' || c == '\\') quoted += '\\';
    if (c == '%') quoted += '%';
    quoted += c;
  }
  quoted += '"';
  return DesktopString(quoted);
}

namespace {

std::string Entry(const fs::path& install_dir, const char* name, const char* exe, const char* wm_class, bool action,
                  const fs::path& icon) {
  const std::string dir = PathToUtf8(install_dir.lexically_normal());
  const std::string exec = DesktopExecArg(PathToUtf8(install_dir / exe));
  const std::string path = DesktopString(dir);
  const std::string icon_value = icon.empty() ? std::string(kIconName) : DesktopString(PathToUtf8(icon.lexically_normal()));
  if (exec.empty() || path.empty() || icon_value.empty()) return {};
  std::string t;
  t += "[Desktop Entry]\n";
  t += "Type=Application\n";
  t += "Version=1.5\n";
  t += std::string("Name=") + name + "\n";
  t += "Exec=" + exec + "\n";
  t += "Path=" + path + "\n";
  t += "Icon=" + icon_value + "\n";
  t += "Terminal=false\n";
  t += "Categories=Game;\n";
  t += std::string("StartupWMClass=") + wm_class + "\n";
  if (action) {
    // The game's entry also opens setup (right-click in the menu).
    t += "Actions=setup;\n\n";
    t += "[Desktop Action setup]\n";
    t += "Name=Open setup\n";
    t += "Exec=" + DesktopExecArg(PathToUtf8(install_dir / kSetupExeName)) + "\n";
  }
  return t;
}

bool WriteText(const fs::path& file, const std::string& text, std::string* error) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  const fs::path tmp = file.parent_path() / (PathToUtf8(file.filename()) + ".fm4ever-new");
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << text;
    if (!f) {
      *error = "can't write " + PathToUtf8(tmp);
      return false;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) {
    *error = "can't write " + PathToUtf8(file) + ": " + ec.message();
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

bool SameFolder(const fs::path& a, const fs::path& b) {
  if (a.empty() || b.empty()) return false;
  fs::path x = a.lexically_normal(), y = b.lexically_normal();
  std::string s = x.generic_string(), t = y.generic_string();
  while (s.size() > 1 && s.back() == '/') s.pop_back();
  while (t.size() > 1 && t.back() == '/') t.pop_back();
  return s == t;
}

}  // namespace

std::string GameDesktopEntry(const fs::path& install_dir, const fs::path& icon) {
  return Entry(install_dir, "FM4ever", kGameExeName, "FM4ever", true, icon);
}

std::string SetupDesktopEntry(const fs::path& install_dir, const fs::path& icon) {
  return Entry(install_dir, "FM4ever Setup", kSetupExeName, "FM4ever-Setup", false, icon);
}

fs::path DesktopEntryFolder(const fs::path& desktop_file) {
  std::ifstream f(desktop_file, std::ios::binary);
  std::string line;
  bool main_group = false;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty() && line[0] == '[') {
      main_group = line == "[Desktop Entry]";
      continue;
    }
    if (main_group && line.rfind("Path=", 0) == 0) return PathFromUtf8(DesktopUnescape(line.substr(5)));
  }
  return {};
}

bool WriteMenuEntries(const fs::path& install_dir, const fs::path& icon_png, const fs::path& data_home,
                      std::string* error) {
  if (data_home.empty()) {
    *error = "no home folder";
    return false;
  }
  const MenuEntryFiles files = MenuEntryPaths(data_home);
  std::error_code ec;
  auto put = [&](const fs::path& from, const fs::path& to) {
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) *error = "can't copy the icon to " + PathToUtf8(to) + ": " + ec.message();
    return !ec;
  };
  // The icons first, each named in its entry by its full path; setup's own when it is there (else the game's).
  fs::path game_icon, setup_icon;
  if (!icon_png.empty() && fs::is_regular_file(icon_png, ec)) {
    if (!put(icon_png, files.icon)) return false;
    game_icon = setup_icon = files.icon;
    const fs::path own = icon_png.parent_path() / (std::string(kSetupIconName) + ".png");
    if (fs::is_regular_file(own, ec)) {
      if (!put(own, files.setup_icon)) return false;
      setup_icon = files.setup_icon;
    } else {
      fs::remove(files.setup_icon, ec);
    }
  }
  const std::string game = GameDesktopEntry(install_dir, game_icon), setup = SetupDesktopEntry(install_dir, setup_icon);
  if (game.empty() || setup.empty()) {
    *error = "the folder's name can't go in a menu entry: " + PathToUtf8(install_dir);
    return false;
  }
  // The setup entry first: the game's, when it is there, says the menu is complete.
  return WriteText(files.setup, setup, error) && WriteText(files.game, game, error);
}

std::vector<fs::path> MenuEntriesFor(const fs::path& install_dir, const fs::path& data_home) {
  std::vector<fs::path> out;
  if (data_home.empty()) return out;
  const MenuEntryFiles files = MenuEntryPaths(data_home);
  std::error_code ec;
  for (const fs::path& f : {files.game, files.setup}) {
    if (fs::is_regular_file(f, ec) && SameFolder(DesktopEntryFolder(f), install_dir)) out.push_back(f);
  }
  if (!out.empty() && fs::is_regular_file(files.icon, ec)) out.push_back(files.icon);
  if (!out.empty() && fs::is_regular_file(files.setup_icon, ec)) out.push_back(files.setup_icon);
  return out;
}

}  // namespace fm4setup
