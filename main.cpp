#define WLR_USE_UNSTABLE

#include <unistd.h>

#include <any>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/shared/parserUtils/ParserUtils.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleEffectContainer.hpp>
#include <hyprland/src/config/lua/bindings/LuaBindingsInternal.hpp>
#include <hyprland/src/config/lua/types/LuaConfigColor.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/input/Keys.hpp>

#include <hyprutils/string/VarList.hpp>

#include <algorithm>

#include "appName.hpp"
#include "barDeco.hpp"
#include "globals.hpp"
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>

extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() { return HYPRLAND_API_VERSION; }

static void exitOmarchyFloating();

static void onNewWindow(PHLWINDOW window) {
  if (!g_pOmarchyFloatingGlobalState)
    return;

  if (std::ranges::any_of(window->presentation().decorations(), [](const auto &d) { return d->getDisplayName() == "Hyprbar"; }))
    return;

  auto bar = makeShared<COmarchyFloatingHyprBar>(window);
  g_pOmarchyFloatingGlobalState->bars.emplace_back(bar);
  bar->m_self = bar;
  HyprlandAPI::addWindowDecoration(OMARCHY_FLOATING_PHANDLE, window, std::move(bar));
}

static void onPreConfigReload() {
  if (!g_pOmarchyFloatingGlobalState)
    return;

  g_pOmarchyFloatingGlobalState->prevButtons = std::move(g_pOmarchyFloatingGlobalState->buttons);
  g_pOmarchyFloatingGlobalState->buttons.clear();
  g_pOmarchyFloatingGlobalState->buttonsTouched = false;
  omarchyAppCacheInvalidate();
}

static void onConfigReloaded() {
  if (!g_pOmarchyFloatingGlobalState)
    return;

  if (Config::mgr() && !Config::mgr()->configVerifPassed() && !g_pOmarchyFloatingGlobalState->buttonsTouched && g_pOmarchyFloatingGlobalState->buttons.empty())
    g_pOmarchyFloatingGlobalState->buttons = std::move(g_pOmarchyFloatingGlobalState->prevButtons);
  g_pOmarchyFloatingGlobalState->prevButtons.clear();
  g_pOmarchyFloatingGlobalState->buttonsTouched = false;

  for (auto &b : g_pOmarchyFloatingGlobalState->bars) {
    if (const auto bar = b.lock())
      bar->onConfigReloaded();
  }
}

static void onUpdateWindowRules(PHLWINDOW window) {
  if (!g_pOmarchyFloatingGlobalState)
    return;

  for (auto &b : g_pOmarchyFloatingGlobalState->bars) {
    const auto bar = b.lock();
    if (!bar || bar->getOwner() != window)
      continue;

    bar->updateRules();
    window->updateWindowData();
    return;
  }
}

// Reads an optional string field of the add_button table into out, leaving it
// as it is when the field is missing. False when the field isn't a string.
static bool optionalLuaString(lua_State *L, const char *field, std::string &out) {
  lua_getfield(L, 1, field);
  const int type = lua_type(L, -1);
  if (type == LUA_TSTRING)
    out = lua_tostring(L, -1);
  lua_pop(L, 1);
  return type == LUA_TNIL || type == LUA_TSTRING;
}

bool SOmarchyFloatingGlobalState::altIsHeld() { return static_cast<bool>(g_pInputManager->getModsFromAllKBs() & Input::HL_MODIFIER_ALT); }

// Key events precede modifier updates. Check once after the input batch.
static void onKey() {
  // A newer check replaces a pending one, which then never runs.
  g_pOmarchyFloatingGlobalState->listeners.altCheck = g_pEventLoopManager->doLaterLock([] {
    const bool HELD = SOmarchyFloatingGlobalState::altIsHeld();
    if (HELD == g_pOmarchyFloatingGlobalState->altHeld)
      return;

    g_pOmarchyFloatingGlobalState->altHeld = HELD;
    if (std::ranges::none_of(g_pOmarchyFloatingGlobalState->buttons, [](const auto &b) { return b.hasAlt(); }))
      return;

    for (auto &b : g_pOmarchyFloatingGlobalState->bars) {
      if (const auto bar = b.lock())
        bar->damageEntire();
    }
  });
}

int newOmarchyFloatingLuaButton(lua_State *L) {
  if (!g_pOmarchyFloatingGlobalState)
    return Config::Lua::Bindings::Internal::configError(L, "add_button: plugin is not initialized");

  g_pOmarchyFloatingGlobalState->buttonsTouched = true;

  if (!lua_istable(L, 1))
    return Config::Lua::Bindings::Internal::configError(
        L, "add_button: expected a table { bg_color, fg_color, size, icon, shape, action, alt_icon, alt_shape, alt_action }");

  SOmarchyFloatingHyprButton button;

  {
    Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

    lua_getfield(L, 1, "bg_color");

    Config::Lua::CLuaConfigColor parser(0);
    auto err = parser.parse(L);
    if (err.errorCode != Config::Lua::PARSE_ERROR_OK)
      return Config::Lua::Bindings::Internal::configError(L, "add_button: failed to parse bg_color");

    button.bgcol = parser.parsed();
  }

  {
    Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

    lua_getfield(L, 1, "fg_color");

    Config::Lua::CLuaConfigColor parser(0);
    auto err = parser.parse(L);
    if (err.errorCode != Config::Lua::PARSE_ERROR_OK)
      return Config::Lua::Bindings::Internal::configError(L, "add_button: failed to parse fg_color");

    button.userfg = true;
    button.fgcol = parser.parsed();
  }

  {
    Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

    lua_getfield(L, 1, "size");

    int isNum = 0;
    const lua_Integer size = lua_tointegerx(L, -1, &isNum);
    if (lua_type(L, -1) != LUA_TNUMBER || !isNum || size < 1 || size > 512)
      return Config::Lua::Bindings::Internal::configError(L, "add_button: size must be an integer between 1 and 512");

    button.size = static_cast<float>(size);
  }

  {
    Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

    lua_getfield(L, 1, "icon");

    if (lua_type(L, -1) != LUA_TSTRING)
      return Config::Lua::Bindings::Internal::configError(L, "add_button: icon must be a string");

    button.icon = lua_tostring(L, -1);
  }

  if (!optionalLuaString(L, "shape", button.shape))
    return Config::Lua::Bindings::Internal::configError(L, "add_button: shape must be a string");

  {
    Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

    lua_getfield(L, 1, "action");

    if (lua_type(L, -1) != LUA_TSTRING)
      return Config::Lua::Bindings::Internal::configError(L, "add_button: action must be a string");

    button.cmd = lua_tostring(L, -1);
  }

  if (!optionalLuaString(L, "alt_action", button.altCmd))
    return Config::Lua::Bindings::Internal::configError(L, "add_button: alt_action must be a string");
  if (!optionalLuaString(L, "alt_icon", button.altIcon))
    return Config::Lua::Bindings::Internal::configError(L, "add_button: alt_icon must be a string");
  if (!optionalLuaString(L, "alt_shape", button.altShape))
    return Config::Lua::Bindings::Internal::configError(L, "add_button: alt_shape must be a string");

  g_pOmarchyFloatingGlobalState->buttons.push_back(std::move(button));

  return 0;
}

static PLUGIN_DESCRIPTION_INFO initializeOmarchyFloating(HANDLE handle) {
  if (g_pOmarchyFloatingGlobalState) {
    exitOmarchyFloating();
    throw std::runtime_error("[hb] Plugin already loaded");
  }

  OMARCHY_FLOATING_PHANDLE = handle;

  const std::string HASH = __hyprland_api_get_hash();
  const std::string CLIENT_HASH = __hyprland_api_get_client_hash();

  if (HASH != CLIENT_HASH) {
    HyprlandAPI::addNotification(OMARCHY_FLOATING_PHANDLE,
                                 "[hyprbars] Failure in initialization: Version mismatch (headers ver is not equal to running hyprland ver)",
                                 CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
    throw std::runtime_error("[hb] Version mismatch");
  }

  auto state = makeUnique<SOmarchyFloatingGlobalState>();

  state->config.barColor = makeShared<Config::Values::CColorValue>("plugin:hyprbars:bar_color", "Change the bar color", 0x88333333);
  state->config.textColor = makeShared<Config::Values::CColorValue>("plugin:hyprbars:col.text", "Change the text color", 0xffffffff);
  state->config.inactiveBarColor =
      makeShared<Config::Values::CColorValue>("plugin:hyprbars:bar_color_inactive", "Inactive title bar color; transparent means use bar_color", 0x00000000);
  state->config.inactiveButtonColor = makeShared<Config::Values::CColorValue>(
      "plugin:hyprbars:inactive_button_color", "Change the inactive button's color. 0x00000000 means unset", 0x00000000);
  state->config.barHeight = makeShared<Config::Values::CIntValue>("plugin:hyprbars:bar_height", "Change the bar's height", 15);
  state->config.barTextSize = makeShared<Config::Values::CIntValue>("plugin:hyprbars:bar_text_size", "Change the bar's text size", 10);
  state->config.barTextWeight =
      makeShared<Config::Values::CFontWeightValue>("plugin:hyprbars:bar_text_weight", "Bar's title text weight (e.g. \"bold\" or an integer 100-1000)", 400);
  state->config.barTitleEnabled =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:bar_title_enabled", "Whether to enable titles in the bar", true);
  state->config.barAppIcon =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:bar_app_icon", "Whether to show the app's icon in the bar", false);
  state->config.barBlur =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:bar_blur", "Whether to enable blur of the bar", false);
  state->config.barTextFont = makeShared<Config::Values::CStringValue>("plugin:hyprbars:bar_text_font", "Bar's text font", "Sans");
  state->config.barTextAlign =
      makeShared<Config::Values::CStringValue>("plugin:hyprbars:bar_text_align", "Bar's text alignment", "center");
  state->config.barPartOfWindow =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:bar_part_of_window", "Whether the bar is a part of the window (reserves space)", true);
  state->config.barPrecedenceOverBorder =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:bar_precedence_over_border", "Whether the bar is before, or after the border", false);
  state->config.barButtonsAlignment =
      makeShared<Config::Values::CStringValue>("plugin:hyprbars:bar_buttons_alignment", "Alignment of the bar buttons", "right");
  state->config.barPadding = makeShared<Config::Values::CIntValue>("plugin:hyprbars:bar_padding", "Padding of the bar", 7);
  state->config.barButtonPadding =
      makeShared<Config::Values::CIntValue>("plugin:hyprbars:bar_button_padding", "Padding of the bar buttons", 5);
  state->config.buttonRounding =
      makeShared<Config::Values::CIntValue>("plugin:hyprbars:button_rounding", "Button corner radius. -1 preserves the upstream circular style", -1);
  state->config.buttonBorderSize =
      makeShared<Config::Values::CIntValue>("plugin:hyprbars:button_border_size", "Width of the button border", 0);
  state->config.buttonBorderColor =
      makeShared<Config::Values::CColorValue>("plugin:hyprbars:button_border_color", "Color of the button border", 0x00000000);
  state->config.enabled = makeShared<Config::Values::CBoolValue>("plugin:hyprbars:enabled", "Whether bars are enabled", false);
  state->config.iconOnHover =
      makeShared<Config::Values::CBoolValue>("plugin:hyprbars:icon_on_hover", "Whether to use an icon on hover of the buttons", false);
  state->config.onDoubleClick =
      makeShared<Config::Values::CStringValue>("plugin:hyprbars:on_double_click", "Action to execute on double click of the bar", "");
  state->config.workspaceTag =
      makeShared<Config::Values::CStringValue>("plugin:hyprbars:workspace_tag", "Restrict bars to windows with this tag", "");

  const SP<Config::Values::IValue> configValues[] = {
      state->config.barColor,
      state->config.textColor,
      state->config.inactiveBarColor,
      state->config.inactiveButtonColor,
      state->config.barHeight,
      state->config.barTextSize,
      state->config.barTextWeight,
      state->config.barTitleEnabled,
      state->config.barAppIcon,
      state->config.barBlur,
      state->config.barTextFont,
      state->config.barTextAlign,
      state->config.barPartOfWindow,
      state->config.barPrecedenceOverBorder,
      state->config.barButtonsAlignment,
      state->config.barPadding,
      state->config.barButtonPadding,
      state->config.buttonRounding,
      state->config.buttonBorderSize,
      state->config.buttonBorderColor,
      state->config.enabled,
      state->config.workspaceTag,
      state->config.iconOnHover,
      state->config.onDoubleClick,
  };

  for (const auto &value : configValues) {
    if (!HyprlandAPI::addConfigValueV2(OMARCHY_FLOATING_PHANDLE, value))
      throw std::runtime_error(std::string("[hb] Failed to register config value ") + value->name());
  }

  if (!HyprlandAPI::addLuaFunction(OMARCHY_FLOATING_PHANDLE, "hyprbars", "add_button", ::newOmarchyFloatingLuaButton))
    throw std::runtime_error("[hb] Failed to register hyprbars.add_button");

  state->altHeld = SOmarchyFloatingGlobalState::altIsHeld();
  g_pOmarchyFloatingGlobalState = std::move(state);
  g_pOmarchyFloatingGlobalState->nobarRuleIdx = Desktop::Rule::windowEffects()->registerEffect("hyprbars:no_bar");
  g_pOmarchyFloatingGlobalState->barColorRuleIdx = Desktop::Rule::windowEffects()->registerEffect("hyprbars:bar_color");
  g_pOmarchyFloatingGlobalState->titleColorRuleIdx = Desktop::Rule::windowEffects()->registerEffect("hyprbars:title_color");

  g_pOmarchyFloatingGlobalState->listeners.key = Event::bus()->m_events.input.keyboard.key.listen([](IKeyboard::SKeyEvent, Event::SCallbackInfo &) { onKey(); });
  g_pOmarchyFloatingGlobalState->listeners.windowOpen = Event::bus()->m_events.window.open.listen([](PHLWINDOW w) { onNewWindow(w); });
  g_pOmarchyFloatingGlobalState->listeners.windowUpdateRules = Event::bus()->m_events.window.updateRules.listen([](PHLWINDOW w) { onUpdateWindowRules(w); });
  g_pOmarchyFloatingGlobalState->listeners.preConfigReload = Event::bus()->m_events.config.preReload.listen([] { onPreConfigReload(); });
  g_pOmarchyFloatingGlobalState->listeners.configReloaded = Event::bus()->m_events.config.reloaded.listen([] { onConfigReloaded(); });

  // add deco to existing windows
  for (auto &w : Desktop::windowState()->windows()) {
    if (!validMapped(w))
      continue;

    onNewWindow(w);
  }

  return {"hyprbars", "A plugin to add title bars to windows.", "Vaxry", "1.0"};
}

static void exitOmarchyFloating() {
  if (!g_pOmarchyFloatingGlobalState)
    return;

  g_pOmarchyFloatingGlobalState->listeners = {};

  if (g_pOmarchyFloatingGlobalState->topEdgeCursorOwner) {
    g_pOmarchyFloatingGlobalState->topEdgeCursorOwner = nullptr;
    Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
  }

  const auto existingBars = g_pOmarchyFloatingGlobalState->bars;
  for (auto &b : existingBars) {
    if (const auto bar = b.lock())
      HyprlandAPI::removeWindowDecoration(OMARCHY_FLOATING_PHANDLE, bar.get());
  }

  for (auto &m : State::monitorState()->monitors())
    m->m_scheduledRecalc = true;

  if (g_pHyprRenderer)
    g_pHyprRenderer->context().m_pass.removeAllOfType("COmarchyFloatingBarPassElement");

  Desktop::Rule::windowEffects()->unregisterEffect(g_pOmarchyFloatingGlobalState->barColorRuleIdx);
  Desktop::Rule::windowEffects()->unregisterEffect(g_pOmarchyFloatingGlobalState->titleColorRuleIdx);
  Desktop::Rule::windowEffects()->unregisterEffect(g_pOmarchyFloatingGlobalState->nobarRuleIdx);
  g_pOmarchyFloatingGlobalState.reset();
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) { return initializeOmarchyFloating(handle); }
APICALL EXPORT void PLUGIN_EXIT() { exitOmarchyFloating(); }
