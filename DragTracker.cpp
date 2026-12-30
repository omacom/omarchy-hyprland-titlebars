#include "DragTracker.hpp"

#include "globals.hpp"

#include <hyprland/src/config/lua/ConfigManager.hpp>
#include <hyprland/src/config/lua/bindings/LuaBindingsInternal.hpp>
#include <hyprland/src/desktop/rule/Rule.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/supplementary/DragController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>

#include <lua.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <vector>

using CCustomEvent = Event::CEventBus::CCustomEvent;

namespace {
  constexpr const char*      LUA_NAMESPACE = "hyprbars";
  constexpr std::string_view RESTORE_TAG   = "snap-restore:";

  SP<CCustomEvent>                 dragStart, dragMove, dragEnd;
  std::vector<CHyprSignalListener> listeners;

  // The drag in progress, from its drag_start to its drag_end.
  struct {
    WP<Layout::ITarget> target;
    PHLWINDOWREF        window;
    // Hyprland floats a tiled window while it is dragged, and tiles it again
    // where it is dropped.
    bool tiled  = false;
    bool active = false;
    // Where the window was picked up, sent with every motion as well: Lua
    // loses its own drag state at a config reload.
    Vector2D from;
  } drag;

  // Where the window of a drag not yet reported lies, taken ahead of each
  // motion: Hyprland reports a motion once it has moved the window by it.
  struct {
    WP<Layout::ITarget> target;
    Vector2D            at;
  } pickup;

  Vector2D cursor() {
    return g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{};
  }

  // Lua gets nil for a window that is gone. drag_start and drag_move also say
  // where the window was picked up.
  void emit(const SP<CCustomEvent>& event, const PHLWINDOWREF& window, const Vector2D& at, const std::optional<Vector2D>& from = std::nullopt) {
    if (!event)
      return;
    std::vector<CCustomEvent::ValidVariant> args = {window, at.x, at.y, drag.tiled};
    if (from)
      args.insert(args.end(), {from->x, from->y});
    if (auto res = event->emit(args); !res)
      LOG(Log::ERR, "[hyprbars] {} failed: {}", event->m_name, res.error());
  }

  struct SRestore {
    Vector2D    size;    // to go back to
    Vector2D    snapped; // the size it was snapped to
    std::string tag;
  };

  std::optional<SRestore> restoreOf(PHLWINDOW window) {
    for (const auto& tag : window->m_ruleApplicator->m_tagKeeper.getTags()) {
      int w = 0, h = 0, sw = 0, sh = 0;
      if (tag.starts_with(RESTORE_TAG) && std::sscanf(tag.c_str() + RESTORE_TAG.size(), "%dx%d/%dx%d", &w, &h, &sw, &sh) == 4 && w > 0 && h > 0)
        return SRestore{{(double)w, (double)h}, {(double)sw, (double)sh}, tag};
    }
    return std::nullopt;
  }

  // As Hyprland's own tag dispatcher: rules matching on the tag apply again.
  void removeTag(PHLWINDOW window, const std::string& tag) {
    if (!window->m_ruleApplicator->m_tagKeeper.applyTag("-" + tag))
      return;
    window->m_ruleApplicator->propertiesChanged(Desktop::Rule::RULE_PROP_TAG);
    window->presentation().refreshValues();
  }

  // The window gets its old size with the pointer on the same spot: the same
  // fraction across, and the same offset into a titlebar above the client area
  // (or the same fraction down inside it). The spot is measured on the window
  // as it lies now: moved along with the pointer already, or, on the motion
  // that reaches binds:drag_threshold, still where it was picked up.
  // False when Hyprland ended the drag over it.
  bool restore(const SP<Layout::ITarget>& target, PHLWINDOW window, const Vector2D& at) {
    const auto saved = restoreOf(window);
    if (!saved || !target->floating())
      return true;
    const auto& [size, snapped, tag] = *saved;
    const auto box                   = target->position();
    removeTag(window, tag);
    if (std::abs(box.w - snapped.x) > 1 || std::abs(box.h - snapped.y) > 1)
      return true; // resized since it was snapped
    const auto ax = std::clamp((at.x - box.x) / std::max(1.0, box.w), 0.0, 1.0);
    const auto oy = at.y < box.y ? at.y - box.y : std::clamp((at.y - box.y) / std::max(1.0, box.h), 0.0, 1.0) * size.y;

    g_layoutManager->setTargetGeom(CBox{at.x - size.x * ax, at.y - oy, size.x, size.y}, target);
    target->warpPositionSize();
    // Re-captures the drag from the new box. Hyprland can reject the drag here
    // instead (a fullscreen window on the workspace), and then ends it.
    const auto& controller = g_layoutManager->dragController();
    return !controller->updateDragWindow() && controller->target() == target;
  }

  void finish(const Vector2D& at) {
    if (!drag.active)
      return;
    const auto window = drag.window;
    drag.target.reset();
    drag.window.reset();
    drag.active = false;
    emit(dragEnd, window, at);
  }

  // A pointer motion, before Hyprland moves a dragged window by it.
  void beforeMotion() {
    const auto& controller = g_layoutManager->dragController();
    const auto  target     = controller->target();
    if (!target || controller->mode() != MBIND_MOVE || (drag.active && drag.target.lock() == target))
      return;
    pickup.target = target;
    pickup.at     = target->position().pos();
  }

  void onMotion() {
    const auto& controller = g_layoutManager->dragController();
    const auto  target     = controller->target();
    if (!target || controller->mode() != MBIND_MOVE)
      return;
    const auto window = target->window();
    if (!window)
      return;

    const auto at = cursor();
    if (drag.active && drag.target.lock() == target) {
      emit(dragMove, window, at, drag.from);
      return;
    }
    finish(at); // a new drag without an end for the last: never leave one open

    // Before the drag is reported: one that ends here was never started.
    const bool TILED = controller->draggingTiled();
    const auto moved = target->position().pos();
    if (!TILED && !restore(target, window, at))
      return;
    // Picked up where it lay before this motion, or where it got its size
    // back just now.
    const auto now  = target->position().pos();
    const auto from = now == moved && pickup.target.lock() == target ? pickup.at : now;
    pickup.target.reset();
    drag.target = target;
    drag.window = window;
    drag.tiled  = TILED;
    drag.from   = from;
    drag.active = true;
    emit(dragStart, window, at, from);
  }

  bool finite(const Vector2D& v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
  }

  // The window an extents() or limits() call names. Hyprland's own reader
  // takes a window object, a selector or nil, and reports a config error for
  // any other type; a call without an argument is one too.
  PHLWINDOW windowArg(lua_State* L, const char* fn) {
    if (lua_gettop(L) < 1) {
      Config::Lua::Bindings::Internal::configError(L, "{}: expected a window object or selector", fn);
      return nullptr;
    }
    return Config::Lua::Bindings::Internal::windowFromLuaSelectorOrObject(L, 1, fn);
  }

  int luaExtents(lua_State* L) {
    const auto window = windowArg(L, "extents");
    if (!window)
      return 0;
    const auto reserved = window->getFullWindowReservedArea();
    if (!finite(reserved.topLeft) || !finite(reserved.bottomRight))
      return 0;
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, reserved.topLeft.x), lua_setfield(L, -2, "left");
    lua_pushnumber(L, reserved.topLeft.y), lua_setfield(L, -2, "top");
    lua_pushnumber(L, reserved.bottomRight.x), lua_setfield(L, -2, "right");
    lua_pushnumber(L, reserved.bottomRight.y), lua_setfield(L, -2, "bottom");
    return 1;
  }

  // Hyprland reports the limits in logical pixels, an X11 app's own hints
  // included (its backend scales them), and no maximum as xdg-shell's
  // {1337420, 694200}.
  int luaLimits(lua_State* L) {
    const auto window = windowArg(L, "limits");
    if (!window)
      return 0;
    const auto push = [L](const char* name, const Vector2D& v, bool lower) {
      lua_createtable(L, 0, 2);
      if (std::isfinite(v.x) && (lower ? v.x > 1 : v.x < 1337420))
        lua_pushnumber(L, v.x), lua_setfield(L, -2, "x");
      if (std::isfinite(v.y) && (lower ? v.y > 1 : v.y < 694200))
        lua_pushnumber(L, v.y), lua_setfield(L, -2, "y");
      lua_setfield(L, -2, name);
    };
    lua_createtable(L, 0, 2);
    if (const auto min = window->minSize())
      push("min", *min, true);
    if (const auto max = window->maxSize())
      push("max", *max, false);
    return 1;
  }

  // Every config reload gives Lua a new state. Hyprland registers a plugin's
  // Lua functions in it again (reinitLuaState), but not its events, which
  // only reach an event handler that was there when they were added. So each
  // reload hands them to the current handler, which refuses the ones it
  // already has: after a plugin load, whose own reload is still running.
  void connectEvents() {
    const auto manager = Config::Lua::mgr();
    if (!manager || !manager->m_eventHandler)
      return;
    for (const auto& event : {dragStart, dragMove, dragEnd})
      if (event)
        (void)manager->m_eventHandler->addCustomEvent(event);
  }
}

void initOmarchyFloatingDragTracker() {
  const std::vector<CCustomEvent::eType> ARGS = {CCustomEvent::TYPE_WINDOW, CCustomEvent::TYPE_DOUBLE, CCustomEvent::TYPE_DOUBLE, CCustomEvent::TYPE_BOOL};
  // drag_start and drag_move have two more: where the window was picked up.
  auto startArgs = ARGS;
  startArgs.insert(startArgs.end(), {CCustomEvent::TYPE_DOUBLE, CCustomEvent::TYPE_DOUBLE});
  dragStart = makeShared<CCustomEvent>("hyprbars.drag_start", startArgs);
  dragMove  = makeShared<CCustomEvent>("hyprbars.drag_move", startArgs);
  dragEnd   = makeShared<CCustomEvent>("hyprbars.drag_end", ARGS);
  for (const auto& event : {dragStart, dragMove, dragEnd}) {
    if (!HyprlandAPI::addEvent(OMARCHY_FLOATING_PHANDLE, event)) {
      exitOmarchyFloatingDragTracker();
      throw std::runtime_error("[hb] Failed to register " + event->m_name);
    }
  }
  for (const auto& [name, fn] : {std::pair{"extents", luaExtents}, std::pair{"limits", luaLimits}}) {
    if (!HyprlandAPI::addLuaFunction(OMARCHY_FLOATING_PHANDLE, LUA_NAMESPACE, name, fn)) {
      exitOmarchyFloatingDragTracker();
      throw std::runtime_error(std::string("[hb] Failed to register hyprbars.") + name);
    }
  }

  const auto& controller = g_layoutManager->dragController();
  listeners.push_back(Event::bus()->m_events.input.mouse.move.listen([](Vector2D, Event::SCallbackInfo&) { beforeMotion(); }));
  listeners.push_back(controller->m_events.motion.listen([] { onMotion(); }));
  // Hyprland ends the drag of a window that closes, too.
  listeners.push_back(controller->m_events.ended.listen([] { finish(cursor()); }));
  listeners.push_back(Event::bus()->m_events.config.reloaded.listen([] { connectEvents(); }));
}

void exitOmarchyFloatingDragTracker() {
  listeners.clear();
  finish(cursor()); // unloaded in the middle of a drag
  for (const auto& event : {dragStart, dragMove, dragEnd})
    if (event)
      HyprlandAPI::removeEvent(OMARCHY_FLOATING_PHANDLE, event->m_name);
  dragStart.reset();
  dragMove.reset();
  dragEnd.reset();
}
