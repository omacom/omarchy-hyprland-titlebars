#pragma once

#include <hyprland/src/plugins/PluginAPI.hpp>

// Keeps Hyprland's window shadows from drawing under titlebars in the app's
// color. Hyprland cuts a shadow out only under the window's surface, so it
// would show through such a bar on a see-through window. False if Hyprland's
// shadow drawing could not be hooked.
bool omarchyHookShadows(HANDLE handle);
void omarchyUnhookShadows(HANDLE handle);
