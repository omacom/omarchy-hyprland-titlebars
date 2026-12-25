#pragma once

#include <map>

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FontWeightValue.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>

inline HANDLE OMARCHY_FLOATING_PHANDLE = nullptr;

struct SOmarchyFloatingHyprButton {
  std::string cmd = "";
  bool userfg = false;
  CHyprColor fgcol = CHyprColor(0, 0, 0, 0);
  CHyprColor bgcol = CHyprColor(0, 0, 0, 0);
  float size = 10;
  std::string icon = "";
  // Names an icon the plugin draws itself, in place of the icon text.
  std::string shape = "";
  // Icon textures keyed by monitor scale x100: a window can be drawn on
  // monitors of different scales in the same frame.
  std::map<int, SP<Render::ITexture>> iconTex;
  // What the button becomes while Alt is held, as the close button turns into
  // a force close. No alt_action means the button doesn't change.
  std::string altCmd = "";
  std::string altIcon = "";
  std::string altShape = "";
  std::map<int, SP<Render::ITexture>> altIconTex;

  bool hasAlt() const { return !altCmd.empty(); }
};

class COmarchyFloatingHyprBar;

struct SOmarchyFloatingGlobalState {
  std::vector<SOmarchyFloatingHyprButton> buttons;
  std::vector<SOmarchyFloatingHyprButton> prevButtons;
  bool buttonsTouched = false;
  std::vector<WP<COmarchyFloatingHyprBar>> bars;
  uint32_t nobarRuleIdx = 0;
  uint32_t barColorRuleIdx = 0;
  uint32_t titleColorRuleIdx = 0;
  // The bar whose top-edge resize cursor is showing. The cursor override is
  // global, so only the bar that set it clears it.
  COmarchyFloatingHyprBar *topEdgeCursorOwner = nullptr;
  static bool altIsHeld();
  bool altHeld = false;

  struct {
    SP<Config::Values::CColorValue> barColor, textColor, inactiveBarColor, inactiveButtonColor, buttonBorderColor;
    SP<Config::Values::CIntValue> barHeight;
    SP<Config::Values::CIntValue> barTextSize;
    SP<Config::Values::CFontWeightValue> barTextWeight;
    SP<Config::Values::CIntValue> barPadding;
    SP<Config::Values::CIntValue> barButtonPadding;
    SP<Config::Values::CIntValue> buttonRounding;
    SP<Config::Values::CIntValue> buttonBorderSize;
    SP<Config::Values::CBoolValue> barBlur, barTitleEnabled, barAppIcon, barPartOfWindow, barPrecedenceOverBorder, enabled, iconOnHover;
    SP<Config::Values::CStringValue> barTextFont, barTextAlign, barButtonsAlignment, onDoubleClick, workspaceTag;
  } config;

  // Declared last so listeners disconnect before state tears down.
  struct {
    CHyprSignalListener key;
    UP<SEventLoopDoLaterLock> altCheck;
    CHyprSignalListener windowOpen;
    CHyprSignalListener windowUpdateRules;
    CHyprSignalListener preConfigReload;
    CHyprSignalListener configReloaded;
  } listeners;
};

inline UP<SOmarchyFloatingGlobalState> g_pOmarchyFloatingGlobalState;
