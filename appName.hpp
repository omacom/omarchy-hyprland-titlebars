#pragma once

#include <string>

// The Name of the desktop entry whose StartupWMClass, or else whose file name,
// matches a window class, or failing both, of the web app entry whose window is
// on the same host as a web app's. Empty when no entry claims the class.
std::string omarchyAppName(const std::string& windowClass);

// The icon file of the desktop entry that claims a window class, or of an icon
// named after the class when no entry does, as the Omarchy shell's dock and
// menu find it. An entry's X-Omarchy-Titlebar-Icon is used ahead of its Icon
// when it names an icon that is installed. Unclaimed Omarchy windows fall back
// to the Omarchy icon.
// Empty when there is none.
std::string omarchyAppIcon(const std::string& windowClass);

// Drops the cached desktop entries and resolved icon paths so the next lookup
// picks up icon set or entry changes after a config reload.
void omarchyAppCacheInvalidate();
bool omarchyAppCanLaunch(const std::string& windowClass);
bool omarchyLaunchWindow(const std::string& windowClass);
