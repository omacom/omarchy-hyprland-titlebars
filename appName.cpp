#include "appName.hpp"

#include <algorithm>
#include <gio/gdesktopappinfo.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {
  struct SEntry {
    std::string id, name, wmClass, icon, titlebarIcon;
    bool        hidden    = false;
    bool        noDisplay = false;
    fs::path    path;
  };

  constexpr size_t                             kMaxResolvedCache = 1024;
  std::vector<SEntry>                          g_entries;
  std::unordered_map<std::string, std::string> g_resolved;
  std::unordered_map<std::string, std::string> g_resolvedIcons;
  std::vector<fs::file_time_type>              g_stamps;
  std::chrono::steady_clock::time_point        g_lastCheck;
  bool                                         g_loaded = false;

  // The XDG data directories, the user's first, each with a subdirectory.
  std::vector<fs::path> dataDirs(const std::string& subdir) {
    std::vector<fs::path> dirs;

    const char* dataHome = std::getenv("XDG_DATA_HOME");
    const char* home     = std::getenv("HOME");
    if (dataHome && *dataHome)
      dirs.emplace_back(fs::path(dataHome) / subdir);
    else if (home && *home)
      dirs.emplace_back(fs::path(home) / ".local/share" / subdir);

    const char*       dataDirs = std::getenv("XDG_DATA_DIRS");
    const std::string list     = dataDirs && *dataDirs ? dataDirs : "/usr/local/share:/usr/share";
    size_t            start    = 0;
    while (start <= list.size()) {
      size_t end = list.find(':', start);
      if (end == std::string::npos)
        end = list.size();
      if (end > start)
        dirs.emplace_back(fs::path(list.substr(start, end - start)) / subdir);
      start = end + 1;
    }

    return dirs;
  }

  std::vector<fs::path> applicationDirs() {
    return dataDirs("applications");
  }

  // An icon name as a file: the scalable app icon first, which is where
  // Omarchy's icon sets put theirs, then the largest fixed size, then pixmaps.
  // Absolute paths are only accepted when supplied by a desktop entry.
  std::string iconFile(const std::string& icon, bool allowAbsolute = false) {
    if (icon.empty() || icon.find('\0') != std::string::npos)
      return "";

    std::error_code ec;
    if (icon.starts_with('/'))
      return allowAbsolute && fs::is_regular_file(icon, ec) ? icon : "";

    if (icon.find('/') != std::string::npos)
      return "";

    std::string name = icon;
    if (name.ends_with(".svg") || name.ends_with(".png"))
      name.resize(name.size() - 4);
    if (name.empty() || name == "." || name == "..")
      return "";

    const auto bases = dataDirs("icons");
    for (const auto& base : bases) {
      const auto file = base / "hicolor/scalable/apps" / (name + ".svg");
      if (fs::is_regular_file(file, ec))
        return file.string();
    }
    for (const auto& base : bases) {
      for (const char* size : {"512x512", "256x256", "128x128", "96x96", "64x64", "48x48", "32x32"}) {
        const auto file = base / "hicolor" / size / "apps" / (name + ".png");
        if (fs::is_regular_file(file, ec))
          return file.string();
      }
    }
    for (const char* extension : {".svg", ".png"}) {
      const auto file = fs::path("/usr/share/pixmaps") / (name + extension);
      if (fs::is_regular_file(file, ec))
        return file.string();
    }

    return "";
  }

  // An entry's icon as a file: the one it names for titlebars when that
  // resolves, as an icon set may not draw it, and its Icon otherwise.
  std::string entryIconFile(const SEntry& entry) {
    const auto file = iconFile(entry.titlebarIcon, true);
    return file.empty() ? iconFile(entry.icon, true) : file;
  }

  // Directory times move when an entry is added, removed or renamed, which is how
  // an installed web app reaches this cache without a Hyprland reload.
  std::vector<fs::file_time_type> stamps(const std::vector<fs::path>& dirs) {
    std::vector<fs::file_time_type> result;
    for (const auto& dir : dirs) {
      std::error_code ec;
      const auto      time = fs::last_write_time(dir, ec);
      result.push_back(ec ? fs::file_time_type::min() : time);
    }
    return result;
  }

  SEntry readEntry(const fs::path& path) {
    SEntry        entry{.id = path.stem().string(), .path = path};
    std::ifstream file(path);
    std::string   line;
    bool          inEntry = false;

    while (std::getline(file, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (line.starts_with('[')) {
        inEntry = line == "[Desktop Entry]";
        continue;
      }
      if (!inEntry)
        continue;
      if (line.starts_with("Name="))
        entry.name = line.substr(5);
      else if (line.starts_with("StartupWMClass="))
        entry.wmClass = line.substr(15);
      else if (line.starts_with("Icon="))
        entry.icon = line.substr(5);
      else if (line.starts_with("X-Omarchy-Titlebar-Icon="))
        entry.titlebarIcon = line.substr(24);
      else if (line.starts_with("Hidden="))
        entry.hidden = line.substr(7) == "true";
      else if (line.starts_with("NoDisplay="))
        entry.noDisplay = line.substr(10) == "true";
    }

    return entry;
  }

  void load(const std::vector<fs::path>& dirs) {
    g_entries.clear();
    g_resolved.clear();
    g_resolvedIcons.clear();

    // Earlier directories win, so a user's own entry overrides the system one.
    std::unordered_set<std::string> seen;
    for (const auto& dir : dirs) {
      std::error_code     ec;
      std::vector<SEntry> dirEntries;
      for (auto it = fs::directory_iterator(dir, ec), end = fs::directory_iterator(); !ec && it != end; it.increment(ec)) {
        const auto&     file = *it;
        std::error_code fileEc;
        if (file.path().extension() != ".desktop" || !file.is_regular_file(fileEc) || !seen.insert(file.path().filename().string()).second)
          continue;
        auto entry = readEntry(file.path());
        if (!entry.hidden && !entry.name.empty())
          dirEntries.push_back(std::move(entry));
      }
      std::ranges::sort(dirEntries, [](const SEntry& a, const SEntry& b) {
        return a.noDisplay != b.noDisplay ? !a.noDisplay : a.id < b.id;
      });
      for (auto& entry : dirEntries)
        g_entries.push_back(std::move(entry));
    }
  }

  std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text;
  }
}

namespace {
  // Reread the entries when a directory holding them has changed, checked at
  // most every couple of seconds.
  void refresh() {
    const auto now = std::chrono::steady_clock::now();
    if (g_loaded && now - g_lastCheck <= std::chrono::seconds(2))
      return;

    g_lastCheck      = now;
    const auto dirs  = applicationDirs();
    auto       times = stamps(dirs);
    if (!g_loaded || times != g_stamps) {
      load(dirs);
      g_stamps = std::move(times);
      g_loaded = true;
    }
  }

  // The entry whose StartupWMClass, or else whose file name, is the class. A
  // web app's window is named after the address it opened at, and its entry
  // names only the window the app starts at, so one opened further into the
  // app (chrome-app.hey.com__messages_new-Default) goes to the entry whose own
  // window is on the same host.
  const SEntry* entryFor(const std::string& windowClass) {
    if (windowClass.empty())
      return nullptr;
    for (const auto& entry : g_entries) {
      if (entry.wmClass == windowClass)
        return &entry;
    }
    const auto wanted = lower(windowClass);
    for (const auto& entry : g_entries) {
      if (!entry.wmClass.empty() && lower(entry.wmClass) == wanted)
        return &entry;
    }
    for (const auto& entry : g_entries) {
      if (lower(entry.id) == wanted)
        return &entry;
    }
    if (const auto end = windowClass.find("__"); windowClass.starts_with("chrome-") && end != std::string::npos && end > 7) {
      const auto host = windowClass.substr(0, end + 2);
      for (const auto& entry : g_entries) {
        if (entry.wmClass.starts_with(host))
          return &entry;
      }
    }
    return nullptr;
  }
}

void omarchyAppCacheInvalidate() {
  g_loaded = false;
}

std::string omarchyAppName(const std::string& windowClass) {
  if (windowClass.empty())
    return "";

  refresh();
  if (const auto cached = g_resolved.find(windowClass); cached != g_resolved.end())
    return cached->second;

  const auto        entry = entryFor(windowClass);
  const std::string name  = entry ? entry->name : "";

  if (g_resolved.size() >= kMaxResolvedCache)
    g_resolved.clear();
  g_resolved[windowClass] = name;
  return name;
}

bool omarchyAppCanLaunch(const std::string& windowClass) {
  refresh();
  return entryFor(windowClass) != nullptr;
}

bool omarchyLaunchWindow(const std::string& windowClass) {
  refresh();
  const auto entry = entryFor(windowClass);
  if (!entry || entry->path.empty())
    return false;

  auto app = g_desktop_app_info_new_from_filename(entry->path.c_str());
  if (!app)
    return false;

  for (auto action = g_desktop_app_info_list_actions(app); action && *action; ++action) {
    auto name = lower(*action);
    std::erase_if(name, [](char c) { return c == '-' || c == '_'; });
    if (name == "newwindow") {
      g_desktop_app_info_launch_action(app, *action, nullptr);
      g_object_unref(app);
      return true;
    }
  }

  const bool launched = g_app_info_launch(G_APP_INFO(app), nullptr, nullptr, nullptr);
  g_object_unref(app);
  return launched;
}

std::string omarchyAppIcon(const std::string& windowClass) {
  if (windowClass.empty())
    return "";

  refresh();
  if (const auto cached = g_resolvedIcons.find(windowClass); cached != g_resolvedIcons.end())
    return cached->second;

  const auto  entry = entryFor(windowClass);
  std::string file  = entry ? entryIconFile(*entry) : "";
  // A window no entry claims may still have an icon named after its class.
  if (file.empty())
    file = iconFile(windowClass);
  // An org.omarchy.<name> TUI may match its own desktop entry or icon (e.g.
  // nvim); Omarchy's own windows fall back to the omarchy icon.
  if (file.empty() && windowClass.starts_with("org.omarchy.")) {
    const auto suffix = windowClass.substr(12);
    const auto sub    = entryFor(suffix);
    file              = sub ? entryIconFile(*sub) : "";
    if (file.empty())
      file = iconFile(suffix);
    if (file.empty())
      file = iconFile("omarchy");
  } else if (file.empty() && lower(windowClass) == "omarchy") {
    file = iconFile("omarchy");
  }

  if (g_resolvedIcons.size() >= kMaxResolvedCache)
    g_resolvedIcons.clear();
  g_resolvedIcons[windowClass] = file;
  return file;
}
