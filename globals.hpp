#pragma once

#include <array>
#include <map>

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/config/values/types/ColorValue.hpp>
#include <hyprland/src/config/values/types/FontWeightValue.hpp>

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
  // Image files that stand in for the whole button, face and icon. The
  // inactive and hover ones fall back to the first.
  std::string image = "";
  std::string imageInactive = "";
  std::string imageHover = "";
  // "left" or "right", or empty to follow bar_buttons_alignment.
  std::string align = "";
  // Icon textures keyed by monitor scale x100: a window can be drawn on
  // monitors of different scales in the same frame.
  std::map<int, SP<Render::ITexture>> iconTex;
};

class COmarchyFloatingHyprBar;
class COmarchyFloatingFrame;

struct SOmarchyFloatingFrameTextures {
  // How long an edge runs before it repeats, in physical pixels. 0 when the
  // image won't load.
  int tile = 0;
  size_t bytes = 0;
  // Top left, top right, bottom left, bottom right; top, bottom, left, right.
  std::array<SP<Render::ITexture>, 4> corners, edges;
};

struct SOmarchyFloatingGlobalState {
  std::vector<SOmarchyFloatingHyprButton> buttons;
  std::vector<SOmarchyFloatingHyprButton> prevButtons;
  bool buttonsTouched = false;
  // Images named in the config, by size and path, until the next reload.
  std::map<std::string, SP<Render::ITexture>> images;
  // Cairo-rendered circular traffic-light faces, keyed by size/scale/colors,
  // until the next reload.
  std::map<std::string, SP<Render::ITexture>> trafficLightTextures;
  std::map<std::string, SOmarchyFloatingFrameTextures> frameTextures;
  // Whether each frame image loads.
  std::map<std::string, bool> frameImages;
  std::vector<WP<COmarchyFloatingHyprBar>> bars;
  std::vector<WP<COmarchyFloatingFrame>> frames;
  uint32_t noframeRuleIdx = 0;
  uint32_t nobarRuleIdx = 0;
  uint32_t barColorRuleIdx = 0;
  uint32_t titleColorRuleIdx = 0;
  // The bar whose top-edge resize cursor is showing. The cursor override is
  // global, so only the bar that set it clears it.
  COmarchyFloatingHyprBar *topEdgeCursorOwner = nullptr;

  struct {
    SP<Config::Values::CColorValue> barColor, textColor, inactiveTextColor, barTextPlate, inactiveBarColor, inactiveButtonColor, buttonBorderColor;
    SP<Config::Values::CIntValue> barHeight;
    SP<Config::Values::CIntValue> barTextSize;
    SP<Config::Values::CFontWeightValue> barTextWeight;
    SP<Config::Values::CIntValue> barPadding;
    SP<Config::Values::CIntValue> barTextPlatePadding;
    SP<Config::Values::CIntValue> barButtonPadding;
    SP<Config::Values::CIntValue> buttonRounding;
    SP<Config::Values::CIntValue> buttonBorderSize;
    SP<Config::Values::CFloatValue> inactiveTitleOpacity;
    SP<Config::Values::CBoolValue> barBlur, barTitleEnabled, barAppIcon, barPartOfWindow, barPrecedenceOverBorder, enabled, iconOnHover, trafficLightButtons;
    SP<Config::Values::CStringValue> barTextFont, barTextAlign, barButtonsAlignment, onDoubleClick, workspaceTag, barImage, barImageInactive, frameImage, frameImageInactive;
    SP<Config::Values::CIntValue> frameSize, frameSlice, frameRepeat;
  } config;

  // Declared last so listeners disconnect before state tears down.
  struct {
    CHyprSignalListener windowOpen;
    CHyprSignalListener windowUpdateRules;
    CHyprSignalListener preConfigReload;
    CHyprSignalListener configReloaded;
  } listeners;
};

inline UP<SOmarchyFloatingGlobalState> g_pOmarchyFloatingGlobalState;
