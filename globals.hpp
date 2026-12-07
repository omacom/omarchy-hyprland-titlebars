#pragma once

#include <map>

#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FontWeightValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Texture.hpp>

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
};

enum class eHyprBarMode : uint8_t {
  NEVER,
  ACTIVE,
  HOVER,
  ALWAYS,
};

class COmarchyFloatingHyprBar;

struct SOmarchyFloatingGlobalState {
  std::vector<SOmarchyFloatingHyprButton> buttons;
  std::vector<SOmarchyFloatingHyprButton> prevButtons;
  bool buttonsTouched = false;
  std::vector<WP<COmarchyFloatingHyprBar>> bars;
  // Touch has no hover: while the last input was a touch gesture a hover-mode
  // bar behaves as if it were in active mode.
  bool lastInputTouch = false;
  uint32_t nobarRuleIdx = 0;
  uint32_t barColorRuleIdx = 0;
  uint32_t titleColorRuleIdx = 0;
  // The bar whose top-edge resize cursor is showing. The cursor override is
  // global, so only the bar that set it clears it.
  COmarchyFloatingHyprBar *topEdgeCursorOwner = nullptr;

  struct {
    SP<Config::Values::CColorValue> barColor, textColor, inactiveBarColor,
        inactiveButtonColor, buttonBorderColor;
    SP<Config::Values::CIntValue> barHeight;
    SP<Config::Values::CIntValue> barTextSize;
    SP<Config::Values::CFontWeightValue> barTextWeight;
    SP<Config::Values::CIntValue> barPadding;
    SP<Config::Values::CIntValue> barButtonPadding;
    SP<Config::Values::CIntValue> buttonRounding;
    SP<Config::Values::CIntValue> showModeCursorProximity;
    SP<Config::Values::CIntValue> buttonBorderSize;
    SP<Config::Values::CBoolValue> barBlur, barTitleEnabled, barAppIcon,
        barPartOfWindow, barPrecedenceOverBorder, iconOnHover;
    SP<Config::Values::CBoolValue> enabled;
    SP<Config::Values::CStringValue> showMode;
    struct SOption {
      std::string path, desc;
      SP<Config::Values::CBoolValue> value;
    };
    std::map<std::string, SOption> typeEnabled; // "floating" / "tiled"
    SP<Config::Values::CStringValue> barTextFont, barTextAlign,
        barButtonsAlignment, onDoubleClick, workspaceTag;
  } config;

  // Declared last so listeners disconnect before state tears down.
  struct {
    CHyprSignalListener windowOpen;
    CHyprSignalListener windowUpdateRules;
    CHyprSignalListener preConfigReload;
    CHyprSignalListener touchDown;
    CHyprSignalListener touchMotion;
    CHyprSignalListener mouseMove;
    CHyprSignalListener mouseButton;
    CHyprSignalListener configReloaded;
  } listeners;
};

inline UP<SOmarchyFloatingGlobalState> g_pOmarchyFloatingGlobalState;
