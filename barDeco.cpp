#include "barDeco.hpp"

#include <ctime>
#include <fstream>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/helpers/MiscFunctions.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/config/shared/parserUtils/ParserUtils.hpp>
#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/protocols/LayerShell.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/algorithm/Algorithm.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

#include "globals.hpp"
#include "BarPassElement.hpp"
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include "appName.hpp"
#include "decorationMode.hpp"
#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <climits>
#include <vector>

// The shared hit-test is recomputed at most once per frame (see
// omarchyOnMouseMoveGlobal); input can arrive far faster than the compositor
// renders. The cheap per-bar evaluation runs on every event, never throttled.
static constexpr std::chrono::milliseconds POINTER_EVAL_INTERVAL{16};
// Dead zone around the cursor-proximity threshold: once shown, a bar stays up
// until the pointer clearly leaves, so jitter at the threshold cannot flap it
// (each show/hide flip repositions the decoration and schedules a recalc).
static constexpr double PROXIMITY_HYSTERESIS = 8.0;
// Stamp of the last shared hit-test computation.
static Time::steady_tp s_lastHitTestEval{};
// One CViewHitTester result shared by every bar for a given pointer position:
// the global mouse-move listener computes it once per event, and isPointerOver
// /inputIsValid reuse it while the pointer hasn't moved, so an event with N
// open windows runs one hit-test instead of N.
static struct {
  std::optional<Vector2D> at;
  PHLWINDOW top;
} s_sharedHitTest;

using namespace Render::GL;

static CHyprColor configColor(Config::INTEGER color) { return CHyprColor{static_cast<uint64_t>(color)}; }
// Visibility limiter (plugin:hyprbars:show_mode): empty/unset means always;
// only "active"/"hover" restrict when a bar is drawn.
static eHyprBarMode parseShowMode(const std::string &s) {
  if (s == "active")
    return eHyprBarMode::ACTIVE;
  if (s == "hover")
    return eHyprBarMode::HOVER;
  return eHyprBarMode::ALWAYS;
}

// True when show_mode_cursor_proximity is explicitly configured. While it is
// left unset, "active" mode simply follows focus and needs no pointer
// tracking; once set (including an explicit 0) both modes gate on the pointer
// being over the window.
static bool proximityConfigured() {
  return CConfigValue<Config::INTEGER>(
             "plugin:hyprbars:show_mode_cursor_proximity")
      .setByUser();
}

// The pointer position only needs tracking when a visibility mode can hide a
// bar, or button icons appear on hover; otherwise mouse motion does no scan.
static bool pointerTrackingNeeded() {
  const auto &mode = g_pOmarchyFloatingGlobalState->config.showMode->value();
  if (mode == "hover")
    return true;
  return mode == "active" && proximityConfigured();
}
static std::string windowCommand(std::string command, const PHLWINDOW &window) {
  // Resolve the decoration owner synchronously. An asynchronously spawned
  // command must not choose its target from whatever happens to be focused.
  constexpr std::string_view token = "%WINDOW%";
  const auto address = std::format("0x{:x}", reinterpret_cast<uintptr_t>(window.get()));
  size_t offset = 0;
  while ((offset = command.find(token, offset)) != std::string::npos) {
    command.replace(offset, token.size(), address);
    offset += address.size();
  }
  return command;
}

void omarchyOnMouseMoveGlobal() {
  const auto &G = *g_pOmarchyFloatingGlobalState;
  if (G.bars.empty())
    return;

  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();

  // Every event evaluates the cheap per-bar state so a show/hide decision
  // crossing a threshold is never dropped (e.g. pointer exits proximity and
  // stops). Only the one shared hit-test is rate-limited to ~frame rate.
  const auto NOW = Time::steadyNow();
  bool dragging = false;
  for (auto &b : G.bars) {
    if (const auto bar = b.lock(); bar && bar->isDragging()) {
      dragging = true;
      break;
    }
  }
  if (dragging)
    s_sharedHitTest.at.reset();
  else if (pointerTrackingNeeded() &&
           NOW - s_lastHitTestEval >= POINTER_EVAL_INTERVAL) {
    s_lastHitTestEval = NOW;
    Desktop::CViewHitTester hitTester{*Desktop::viewState()};
    s_sharedHitTest.at = MOUSE;
    s_sharedHitTest.top = hitTester.windowAt(
        MOUSE, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS |
                   Desktop::View::ALLOW_FLOATING);
  } else if (!pointerTrackingNeeded())
    s_sharedHitTest.at.reset();

  for (auto &b : G.bars) {
    if (const auto bar = b.lock())
      bar->onMouseMove(MOUSE);
  }
}


COmarchyFloatingHyprBar::COmarchyFloatingHyprBar(PHLWINDOW pWindow) : IHyprWindowDecoration(pWindow) {
  m_pWindow = pWindow;

  if (const auto PMONITOR = pWindow->m_monitor.lock())
    PMONITOR->m_scheduledRecalc = true;

  // button events
  m_pMouseButtonCallback =
      Event::bus()->m_events.input.mouse.button.listen([&](IPointer::SButtonEvent e, Event::SCallbackInfo &info) { onMouseButton(info, e); });
  m_pTouchDownCallback = Event::bus()->m_events.input.touch.down.listen([&](ITouch::SDownEvent e, Event::SCallbackInfo &info) { onTouchDown(info, e); });
  m_pTouchUpCallback = Event::bus()->m_events.input.touch.up.listen([&](ITouch::SUpEvent e, Event::SCallbackInfo &info) { onTouchUp(info, e); });

  // move events
  m_pTouchMoveCallback = Event::bus()->m_events.input.touch.motion.listen([&](ITouch::SMotionEvent e, Event::SCallbackInfo &info) { onTouchMove(info, e); });
  m_pFocusCallback = Event::bus()->m_events.window.active.listen(
      [&](PHLWINDOW w, Desktop::eFocusReason) { updateFocus(w); });

  m_focused = Desktop::focusState()->window() == pWindow;

  Animation::mgr()->createAnimation(configColor(g_pOmarchyFloatingGlobalState->config.barColor->value()), m_cRealBarColor,
                                    Config::animationTree()->getAnimationPropertyConfig("border"), pWindow, AVARDAMAGE_NONE);
  m_cRealBarColor->setUpdateCallback([&](auto) { damageEntire(); });
}

void COmarchyFloatingHyprBar::restoreDragSettings() {
  if (m_bDragCenterOverridden) {
    static const auto DCENTER =
        CConfigValue<Config::BOOL>("binds:drag_center_window");
    if (DCENTER.good())
      *DCENTER.ptr() = m_prevDragCenter;
    m_bDragCenterOverridden = false;
  }
}
COmarchyFloatingHyprBar::~COmarchyFloatingHyprBar() {
  restoreDragSettings();
  clearTopEdgeCursor();
  if (g_pOmarchyFloatingGlobalState)
    std::erase(g_pOmarchyFloatingGlobalState->bars, m_self);
}

eHyprBarMode COmarchyFloatingHyprBar::combinedMode() const {
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW)
    return eHyprBarMode::NEVER;

  // A native tiled titlebar drag temporarily floats the window. The bar must
  // keep following the window's type at press time until the drag ends, so a
  // floating-disabled + tiled-enabled config doesn't hide the bar mid-drag.
  const bool dragging = m_bDragPending || m_bDraggingThis;
  const bool floating = dragging && m_dragStartFloating.has_value()
                            ? *m_dragStartFloating
                            : PWINDOW->isFloating();

  // Per-window-type enablement. A window is either floating or tiled, so its
  // type selects exactly one of the two keys below.
  // `enabled` is the legacy option: historically it was the only switch and
  // meant "bars on floating windows". It is kept as the old spelling for
  // `floating_enabled`. Floating visibility therefore resolves to the newer
  // `floating_enabled` when it is set, otherwise to legacy `enabled`. Tiled
  // windows are controlled solely by `tiled_enabled` (default off) and are
  // independent of `enabled`.
  if (floating) {
    CConfigValue<Config::BOOL> floatingOpt("plugin:hyprbars:floating_enabled");
    const bool show =
        floatingOpt.good() && floatingOpt.setByUser()
            ? *floatingOpt
            : g_pOmarchyFloatingGlobalState->config.enabled->value();
    if (!show)
      return eHyprBarMode::NEVER;
    return parseShowMode(
        g_pOmarchyFloatingGlobalState->config.showMode->value());
  }

  CConfigValue<Config::BOOL> tiledOpt("plugin:hyprbars:tiled_enabled");
  if (tiledOpt.good() && tiledOpt.setByUser() && *tiledOpt)
    return parseShowMode(
        g_pOmarchyFloatingGlobalState->config.showMode->value());

  return eHyprBarMode::NEVER;
}

bool COmarchyFloatingHyprBar::isEffectivelyShown() const {
  if (m_hidden)
    return false;
  switch (combinedMode()) {
  case eHyprBarMode::NEVER:
    return false;
  case eHyprBarMode::ACTIVE:
    // Without an explicit proximity limit, active shows on the focused
    // window only, with no pointer tracking.
    if (!proximityConfigured())
      return m_focused;
    {
      // Same proximity gate as withinProximity(), plus a small hysteresis so
      // jitter at the threshold cannot flap the bar once shown.
      const double PROX =
          g_pOmarchyFloatingGlobalState->config.showModeCursorProximity->value();
      if (PROX <= 0)
        return m_focused && isPointerOver();
      return m_focused && isPointerOver() &&
             (isPointerOverBar() ||
              proximityDistance() <=
                  PROX + (m_bLastEnabledState ? PROXIMITY_HYSTERESIS : 0.0));
    }
  case eHyprBarMode::ALWAYS:
    return true;
  case eHyprBarMode::HOVER:
    // Touch has no hover: while a touch gesture was the last input, fall
    // back to active mode.
    if (g_pOmarchyFloatingGlobalState->lastInputTouch)
      return proximityConfigured() ? (m_focused && withinProximity())
                                   : m_focused;
    {
      // Dragging keeps the bar up wherever the window goes; pointer-anchored
      // hiding would fire while the window moves under the cursor.
      if (m_bDraggingThis || m_bDragPending)
        return true;
      const double PROX = g_pOmarchyFloatingGlobalState->config
                              .showModeCursorProximity->value();
      if (PROX <= 0)
        return isPointerOver();
      // Show/hide transition on one quantity: d = distance from the cursor
      // to the window's top. The pointer must be over the window or bar
      // first (hovering in the empty space above must not show).
      if (!isPointerOver()) {
        return false;
      }
      const double LIMIT =
          PROX + (m_bLastEnabledState ? PROXIMITY_HYSTERESIS : 0.0);
      return isPointerOverBar() || proximityDistance() <= LIMIT;
    }
  }
  return false;
}

double COmarchyFloatingHyprBar::proximityDistance() const {
  const auto WIN = m_pWindow.lock();
  if (!validMapped(WIN))
    return std::numeric_limits<double>::max();
  const auto PWORKSPACE = WIN->m_workspace;
  const auto WORKSPACEOFFSET =
      PWORKSPACE && !(WIN->m_state & Desktop::View::WINDOW_STATE_PINNED)
          ? PWORKSPACE->m_renderOffset->value()
          : Vector2D();
  const auto reserved = WIN->getFullWindowReservedArea();
  // Floating windows do not move for their own bar; tiled windows subtract
  // their top reservation so the reference is stable across show/hide.
  const double reservedTop = WIN->isFloating() ? 0.0 : reserved.topLeft.y;
  return std::abs(g_pInputManager->getMouseCoordsInternal().y -
                  (WIN->position(Desktop::View::IGeometric::GEOMETRIC_GOAL).y +
                   WIN->presentation().floatingOffset().y + WORKSPACEOFFSET.y -
                   reservedTop));
}

bool COmarchyFloatingHyprBar::withinProximity() const {
  const auto PROX =
      g_pOmarchyFloatingGlobalState->config.showModeCursorProximity->value();
  // Unset (0) keeps the current behavior: no distance restriction.
  if (PROX <= 0)
    return true;
  return proximityDistance() <= static_cast<double>(PROX);
}

void COmarchyFloatingHyprBar::applyShownStateChange() {
  const auto ENABLED = isEffectivelyShown();
  if (ENABLED == m_bLastEnabledState)
    return;
  m_bLastEnabledState = ENABLED;
  applyShownGeometry();
}

void COmarchyFloatingHyprBar::applyShownGeometry() {
  if (const auto PWINDOW = m_pWindow.lock(); PWINDOW) {
    if (const auto monitor = PWINDOW->m_monitor.lock())
      monitor->m_scheduledRecalc = true;
    // A monitor recalc does not re-position a fullscreened window when other
    // windows share the layout; mirror how Hyprland refreshes a window after
    // a decoration layout change (forceRecalcFor + target recalc) so it
    // reclaims (or yields) the bar's reserved strip on hide/show.
    if (Fullscreen::controller()->isFullscreen(PWINDOW)) {
      g_pDecorationPositioner->forceRecalcFor(PWINDOW);
      PWINDOW->layoutTarget()->recalc();
    }
  }
  g_pDecorationPositioner->repositionDeco(this);
  damageEntire();
}

void COmarchyFloatingHyprBar::refreshShownState() {
  // Input-kind flips (touch -> mouse or back) change what a hover-mode bar
  // draws; re-evaluate without waiting for a motion or focus event.
  applyShownStateChange();
}

void COmarchyFloatingHyprBar::updateFocus(PHLWINDOW activeWindow) {
  const auto focused = m_pWindow.lock() == activeWindow;
  if (focused == m_focused)
    return;
  m_focused = focused;
  applyShownStateChange();
}

void COmarchyFloatingHyprBar::updateHover() {
  // A drag keeps the bar up under the pointer, wherever the window goes.
  if (m_bDraggingThis || m_bDragPending)
    return;
  // Modes that gate on the pointer (active/hover) re-evaluate on motion;
  // always-visible bars never need to.
  if (combinedMode() == eHyprBarMode::ALWAYS)
    return;
  applyShownStateChange();
}

CBox COmarchyFloatingHyprBar::barBand() const {
  const auto WIN = m_pWindow.lock();
  CBox band;
  if (!validMapped(WIN))
    return band;

  const auto PWORKSPACE = WIN->m_workspace;
  const auto WORKSPACEOFFSET =
      PWORKSPACE && !(WIN->m_state & Desktop::View::WINDOW_STATE_PINNED)
          ? PWORKSPACE->m_renderOffset->value()
          : Vector2D();

  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto BORDER = WIN->presentation().borderSize();

  // The band above the window's content box where the positioner puts the bar.
  band = CBox(WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x +
                  WIN->presentation().floatingOffset().x,
              WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y +
                  WIN->presentation().floatingOffset().y - HEIGHT - BORDER,
              WIN->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x,
              HEIGHT + BORDER);
  band.translate(WORKSPACEOFFSET);

  // On floating windows the real placement can differ (floating offset, border
  // precedence, rounding); include the live assigned box when there is one.
  const auto BARASSIGNED = assignedBoxGlobal();
  if (BARASSIGNED.w > 0 && BARASSIGNED.h > 0) {
    const double right =
        std::max(band.x + band.w, BARASSIGNED.x + BARASSIGNED.w);
    const double bottom =
        std::max(band.y + band.h, BARASSIGNED.y + BARASSIGNED.h);
    band.x = std::min(band.x, BARASSIGNED.x);
    band.y = std::min(band.y, BARASSIGNED.y);
    band.w = right - band.x;
    band.h = bottom - band.y;
  }
  return band;
}

CBox COmarchyFloatingHyprBar::hoverRegion() const {
  const auto WIN = m_pWindow.lock();
  CBox region;
  if (!validMapped(WIN))
    return region;

  const auto PWORKSPACE = WIN->m_workspace;
  const auto WORKSPACEOFFSET =
      PWORKSPACE && !(WIN->m_state & Desktop::View::WINDOW_STATE_PINNED)
          ? PWORKSPACE->m_renderOffset->value()
          : Vector2D();

  region = CBox(WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x +
                    WIN->presentation().floatingOffset().x,
                WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y +
                    WIN->presentation().floatingOffset().y,
                WIN->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x,
                WIN->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y);
  region.translate(WORKSPACEOFFSET);

  const auto BAND = barBand();
  const double right = std::max(region.x + region.w, BAND.x + BAND.w);
  const double bottom = std::max(region.y + region.h, BAND.y + BAND.h);
  region.x = std::min(region.x, BAND.x);
  region.y = std::min(region.y, BAND.y);
  region.w = right - region.x;
  region.h = bottom - region.y;
  return region;
}

bool COmarchyFloatingHyprBar::isPointerOver() const {
  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();
  if (!hoverRegion().containsPoint(MOUSE))
    return false;

  // Only the window's actual rectangle (and its drawn bar) count; the
  // reserved band above the window must not, or the bar pre-shows before the
  // pointer reaches the window (which also feeds flicker).
  const auto WIN = m_pWindow.lock();
  CBox winBox;
  if (WIN) {
    winBox = {WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x +
                  WIN->presentation().floatingOffset().x,
              WIN->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y +
                  WIN->presentation().floatingOffset().y,
              WIN->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x,
              WIN->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y};
    // Match hoverRegion(): slide with the workspace during workspace
    // transitions. Pinned windows stay fixed.
    const auto PWORKSPACE = WIN->m_workspace;
    const auto WORKSPACEOFFSET =
        PWORKSPACE && !(WIN->m_state & Desktop::View::WINDOW_STATE_PINNED)
            ? PWORKSPACE->m_renderOffset->value()
            : Vector2D();
    winBox.translate(WORKSPACEOFFSET);
  }
  const bool insideWindow = winBox.containsPoint(MOUSE);
  const bool onDrawnBar = assignedBoxGlobal().containsPoint(MOUSE);

  // Overlapping floating windows: only the topmost window under the pointer
  // counts; a covered window must not hover-show its bar.
  // Reuse the single hit-test computed for this pointer position by
  // omarchyOnMouseMoveGlobal(); fall back to computing (and caching) it here
  // for calls from elsewhere (presses, draws).
  PHLWINDOW TOP;
  if (s_sharedHitTest.at == MOUSE)
    TOP = s_sharedHitTest.top;
  else {
    Desktop::CViewHitTester hitTester{*Desktop::viewState()};
    TOP = hitTester.windowAt(MOUSE, Desktop::View::RESERVED_EXTENTS |
                                       Desktop::View::INPUT_EXTENTS |
                                       Desktop::View::ALLOW_FLOATING);
    s_sharedHitTest.at = MOUSE;
    s_sharedHitTest.top = TOP;
  }
  if (TOP == m_pWindow)
    return insideWindow || onDrawnBar;
  if (TOP)
    return false;
  return insideWindow || onDrawnBar;
}

bool COmarchyFloatingHyprBar::isPointerOverBar() const {
  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();
  // Only the live drawn bar counts (the assigned box, which is what is
  // rendered). No geometric overreach: proximity remains the strict gate for
  // approaching from outside, while hovering the bar itself keeps it shown.
  const auto BAR = assignedBoxGlobal();
  return BAR.w > 0 && BAR.h > 0 && BAR.containsPoint(MOUSE);
}

SDecorationPositioningInfo COmarchyFloatingHyprBar::getPositioningInfo() {
  const auto HEIGHT = std::max<Config::INTEGER>(0, g_pOmarchyFloatingGlobalState->config.barHeight->value());
  const auto SHOWN = isEffectivelyShown();
  const auto PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();

  SDecorationPositioningInfo info;
  info.policy = SHOWN ? DECORATION_POSITION_STICKY : DECORATION_POSITION_ABSOLUTE;
  info.edges = DECORATION_EDGE_TOP;
  info.priority = PRECEDENCE ? 10005 : 5000;
  info.reserved = true;
  info.desiredExtents = {{0, SHOWN ? HEIGHT : 0}, {0, 0}};
  return info;
}

void COmarchyFloatingHyprBar::onPositioningReply(const SDecorationPositioningReply &reply) {
  if (reply.assignedGeometry.size() != m_bAssignedBox.size())
    m_bWindowSizeChanged = true;

  m_bAssignedBox = reply.assignedGeometry;
}

std::string COmarchyFloatingHyprBar::getDisplayName() { return "Hyprbar"; }

bool COmarchyFloatingHyprBar::inputIsValid() {
  const auto PWINDOW = m_pWindow.lock();
  if (!validMapped(PWINDOW) || !isEffectivelyShown())
    return false;

  if (g_pSeatManager->m_seatGrab && (!PWINDOW->wlSurface() || !g_pSeatManager->m_seatGrab->accepts(PWINDOW->wlSurface()->resource())))
    return false;

  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();
  auto PMONITOR = State::monitorState()->query().vec(MOUSE).run();

  if (!PMONITOR)
    return false;

  Desktop::CViewHitTester hitTester{*Desktop::viewState()};

  // Same shared hit-test as isPointerOver(); the layer checks below still use
  // this event's own tester.
  PHLWINDOW WINDOWATCURSOR;
  if (s_sharedHitTest.at == MOUSE)
    WINDOWATCURSOR = s_sharedHitTest.top;
  else {
    WINDOWATCURSOR = hitTester.windowAt(MOUSE, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);
    s_sharedHitTest.at = MOUSE;
    s_sharedHitTest.top = WINDOWATCURSOR;
  }

  auto focusState = Desktop::focusState();
  auto window = focusState->window();

  // The focused window's bar can sit under another window, and a press there
  // belongs to that window.
  if (WINDOWATCURSOR != m_pWindow && (m_pWindow != window || WINDOWATCURSOR))
    return false;

  PHLLS foundSurface = nullptr;
  Vector2D surfaceCoords;

  // Check Top Layer
  hitTester.layerSurfaceAt(MOUSE, &PMONITOR->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP], &surfaceCoords, &foundSurface);
  if (foundSurface)
    return false;

  // Check Overlay Layer
  hitTester.layerSurfaceAt(MOUSE, &PMONITOR->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY], &surfaceCoords, &foundSurface);
  if (foundSurface)
    return false;

  return true;
}

void COmarchyFloatingHyprBar::onMouseButton(Event::SCallbackInfo &info, IPointer::SButtonEvent e) {
  if (e.button != BTN_LEFT)
    return;

  if (e.state != WL_POINTER_BUTTON_STATE_PRESSED) {
    // A titlebar drag can finish over a panel or another surface.
    if (m_bDraggingThis || m_bCancelledDown || m_bDragPending)
      handleUpEvent(info);
    return;
  }

  if (!inputIsValid())
    return;

  handleDownEvent(info, std::nullopt);
}

void COmarchyFloatingHyprBar::onTouchDown(Event::SCallbackInfo &info, ITouch::SDownEvent e) {
  // Don't do anything if you're already grabbed a window with another finger
  if (!inputIsValid() || e.touchID != 0)
    return;

  handleDownEvent(info, e);
}

void COmarchyFloatingHyprBar::onTouchUp(Event::SCallbackInfo &info, ITouch::SUpEvent e) {
  // A tap on a button, or a double tap, leaves no drag pending, and its press
  // was taken all the same: left armed, the bar would swallow the release of
  // the next mouse click in the window.
  if (!m_bTouchEv || e.touchID != m_touchId || !(m_bDragPending || m_bCancelledDown || m_bDraggingThis))
    return;

  handleUpEvent(info);
}

void COmarchyFloatingHyprBar::onMouseMove(Vector2D coords) {
  // A press that may turn into a drag must track the pointer at full event
  // rate, wherever it is. Everything else only cares about the pointer being
  // near this window or its bar.
  if (m_bDragPending && !m_bTouchEv && validMapped(m_pWindow) && m_touchId == 0) {
    handleMovement();
    return;
  }

  // An active drag pins the bar's visibility and cursor under the pointer; no
  // other state depends on the pointer position.
  if (m_bDraggingThis)
    return;

  // Visibility must be re-evaluated even when the pointer leaves the window
  // (e.g. into a top panel/layer above it): hiding there is what releases the
  // reserved strip. The per-bar work below is gated to the drawn bar or is a
  // cheap rect check, so no region short-cut is needed.
  damageOnButtonHover();
  if (pointerTrackingNeeded())
    updateHover();
  updateTopEdgeCursor();
}

void COmarchyFloatingHyprBar::onTouchMove(Event::SCallbackInfo &info, ITouch::SMotionEvent e) {
  if (!m_bDragPending || !m_bTouchEv || !validMapped(m_pWindow) || e.touchID != m_touchId)
    return;

  if (!m_bDraggingThis) {
    // Initial setup for dragging a window.
    (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_ENABLE, m_pWindow.lock());
    // Pin it so you can change workspaces while dragging a window
    (void)Config::Actions::pinWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_ENABLE, m_pWindow.lock());

    g_layoutManager->beginDragTarget(m_pWindow.lock()->layoutTarget(), MBIND_MOVE);
    m_bDraggingThis = true;
  }
}

void COmarchyFloatingHyprBar::handleDownEvent(Event::SCallbackInfo &info, std::optional<ITouch::SDownEvent> touchEvent) {
  m_bTouchEv = touchEvent.has_value();
  if (m_bTouchEv)
    m_touchId = touchEvent.value().touchID;

  const auto PWINDOW = m_pWindow.lock();

  auto COORDS = cursorRelativeToBar();
  if (m_bTouchEv) {
    ITouch::SDownEvent e = touchEvent.value();
    PHLMONITOR PMONITOR = nullptr;
    for (auto &m : State::monitorState()->monitors()) {
      if (m->m_name == (!e.device->m_boundOutput.empty() ? e.device->m_boundOutput : "")) {
        PMONITOR = m;
        break;
      }
    }
    PMONITOR = PMONITOR ? PMONITOR : Desktop::focusState()->monitor();
    COORDS = Vector2D(PMONITOR->m_position.x + e.pos.x * PMONITOR->m_size.x, PMONITOR->m_position.y + e.pos.y * PMONITOR->m_size.y) - assignedBoxGlobal().pos();
  }

  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto ALIGNBUTTONS = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value();
  const auto ON_DOUBLE_CLICK = g_pOmarchyFloatingGlobalState->config.onDoubleClick->value();

  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";

  // Hyprland measures its border resize band from the window's content, so for
  // a titled window the band sits under the bar and the edge above the bar
  // never resizes. A press in the band at the bar's top starts that resize here.
  if (!m_bTouchEv && startTopEdgeResize(info, PWINDOW, COORDS))
    return;

  if (!VECINRECT(COORDS, 0, 0, assignedBoxGlobal().w, HEIGHT - 1)) {

    if (m_bDraggingThis) {
      if (m_bTouchEv)
        (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_DISABLE);
      g_layoutManager->endDragTarget();
      LOG(Log::DEBUG, "[hyprbars] Dragging ended on {:x}", (uintptr_t)PWINDOW.get());
    }

    m_bDraggingThis = false;
    m_bDragPending = false;
    m_dragStartFloating.reset();
    m_bTouchEv = false;
    return;
  }

  if (Desktop::focusState()->window() != PWINDOW)
    Desktop::focusState()->fullWindowFocus(PWINDOW, Desktop::FOCUS_REASON_CLICK);

  if (PWINDOW->isFloating())
    Desktop::windowState()->raise(PWINDOW);

  info.cancelled = true;
  m_bCancelledDown = true;

  if (doButtonPress(BARPADDING, BARBUTTONPADDING, HEIGHT, COORDS, BUTTONSRIGHT))
    return;

  if (!ON_DOUBLE_CLICK.empty() &&
      std::chrono::duration_cast<std::chrono::milliseconds>(Time::steadyNow() - m_lastMouseDown).count() < 400 /* Arbitrary delay I found suitable */) {
    Config::Supplementary::executor()->spawn(windowCommand(ON_DOUBLE_CLICK, PWINDOW));
    m_lastMouseDown = {};
    m_bDragPending = false;
    m_dragStartFloating.reset();
  } else {
    m_lastMouseDown = Time::steadyNow();
    m_bDragPending = true;
    m_grabOffsetY = COORDS.y;
    m_dragStartFloating = PWINDOW->isFloating();
  }
}

// The band that resizes the window from the top, with the cursor shape that
// says so, or nothing outside it. It runs from a few pixels into the bar out
// over the border and the grab area beyond it, across the bar's width and the
// grab area at its corners. The part above the bar alone is as thin as the
// border and grab area, which is hard to find with nothing pointing it out.
std::string COmarchyFloatingHyprBar::topEdgeShapeAt(PHLWINDOW window, const Vector2D &coords) {
  static const auto RESIZEONBORDER = CConfigValue<Config::INTEGER>("general:resize_on_border");
  static const auto EXTENDGRAB = CConfigValue<Config::INTEGER>("general:extend_border_grab_area");
  constexpr double INSET = 4;

  if (m_hidden || !*RESIZEONBORDER || !window || !window->isFloating() || Fullscreen::controller()->isFullscreen(window))
    return {};

  const double GRAB = window->presentation().borderSize() + *EXTENDGRAB;
  const double WIDTH = assignedBoxGlobal().w;
  // The band stops short of the buttons, which sit centered in the bar: a
  // press on the top of a tall one is still a press on the button.
  const double HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  if (HEIGHT < 1)
    return {};
  double       DEPTH  = std::min(INSET, HEIGHT / 4.0);
  for (const auto &button : g_pOmarchyFloatingGlobalState->buttons)
    DEPTH = std::clamp((HEIGHT - button.size) / 2.0, 0.0, DEPTH);
  if (coords.y >= DEPTH || coords.y < -GRAB || coords.x < -GRAB || coords.x >= WIDTH + GRAB)
    return {};

  if (coords.x < 0)
    return "top_left_corner";
  if (coords.x >= WIDTH)
    return "top_right_corner";
  return "top_side";
}

// Hyprland points out the border it resizes from, but it measures that border
// from the window's content, under the bar, so it never shows over the band
// this bar resizes from. Show it there instead.
void COmarchyFloatingHyprBar::updateTopEdgeCursor() {
  if (m_bDraggingThis)
    return;

  const auto window = m_pWindow.lock();
  auto shape = topEdgeShapeAt(window, cursorRelativeToBar());
  if (!shape.empty() && (!isEffectivelyShown() || !inputIsValid()))
    shape.clear();

  if (shape.empty()) {
    clearTopEdgeCursor();
    return;
  }

  auto &owner = g_pOmarchyFloatingGlobalState->topEdgeCursorOwner;
  if (owner == this && shape == m_topEdgeShape)
    return;
  if (owner && owner != this)
    owner->m_topEdgeShape.clear();

  owner = this;
  m_topEdgeShape = shape;
  Pointer::Cursor::overrideController->setOverride(shape, Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
}

void COmarchyFloatingHyprBar::clearTopEdgeCursor() {
  if (!g_pOmarchyFloatingGlobalState)
    return;
  auto &owner = g_pOmarchyFloatingGlobalState->topEdgeCursorOwner;
  if (owner != this)
    return;

  owner = nullptr;
  m_topEdgeShape.clear();
  Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
}

bool COmarchyFloatingHyprBar::startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window, const Vector2D &coords) {
  const auto shape = topEdgeShapeAt(window, coords);
  if (shape.empty())
    return false;

  if (Desktop::focusState()->window() != window)
    Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
  Desktop::windowState()->raise(window);

  const auto corner = shape == "top_left_corner"  ? Layout::CORNER_TOPLEFT
                    : shape == "top_right_corner" ? Layout::CORNER_TOPRIGHT
                                                  : Layout::CORNER_TOP;
  g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_RESIZE, corner);

  // The press never reaches Hyprland, so neither does the release: the up
  // handler ends the resize the way it ends a titlebar drag.
  info.cancelled = true;
  m_bCancelledDown = true;
  m_bDraggingThis = true;
  m_bDragPending = false;
  m_dragStartFloating.reset();
  return true;
}

void COmarchyFloatingHyprBar::handleUpEvent(Event::SCallbackInfo &info) {
  // Only the bar that took the press gets here, and its window can have lost
  // focus by the release, as one minimized from its own button has. The
  // release is still this bar's: left armed, it would swallow the release of
  // a later click in the window, and the app would see the button held down.
  if (m_bCancelledDown)
    info.cancelled = true;

  m_bCancelledDown = false;

  if (m_bDraggingThis) {
    const bool MOVING = !m_bTouchEv && g_layoutManager->dragController()->mode() == MBIND_MOVE;
    g_layoutManager->endDragTarget();
    m_bDraggingThis = false;
    if (m_bTouchEv)
      (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_DISABLE);
    else if (MOVING)
      keepTitlebarReachable();

    LOG(Log::DEBUG, "[hyprbars] Dragging ended on {:x}", (uintptr_t)m_pWindow.lock().get());
  }

  restoreDragSettings();
  m_bDragPending = false;
  m_dragStartFloating.reset();
  m_bTouchEv = false;
  m_touchId = 0;
  updateTopEdgeCursor();
}

void COmarchyFloatingHyprBar::handleMovement() {
  const auto window = m_pWindow.lock();
  if (m_bDraggingThis)
    return;
  if (!m_bTouchEv) {
    // A plain click never picks the window up: a drag only starts once the
    // press has been held long enough (clicks release far sooner).
    const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(
                          Time::steadyNow() - m_lastMouseDown)
                          .count();
    if (held < 75)
      return;
    // The press time did its job; clear it now that the drag is committed,
    // so a later press is not mistaken for a double click.
    m_lastMouseDown = {};
  }
  const auto cursor = g_pInputManager->getMouseCoordsInternal();
  const auto bar = assignedBoxGlobal();
  const auto anchor = std::clamp((cursor.x - bar.x) / std::max(1.0, bar.w), 0.0, 1.0);
  const auto offset = std::clamp(cursor.y - bar.y, 0.0, std::max(0.0, bar.h));
  const bool maximized = Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED);
  // Maximized titlebar drags: the window was fullscreened, so the drag's
  // first job is to restore it while keeping the grab point under the cursor.
  // Two different strategies apply, and they must stay separate:
  //
  // - Floating windows keep their geometry when un-fullscreened, so we
  //   restore and place them ourselves with the grab point preserved.
  //   This is the established, working behavior: do not change it.
  // - Tiled windows are re-placed by their tile layout immediately after an
  //   un-fullscreen, so any manual placement is wiped out before the drag can
  //   use it — and converting the window to floating would permanently break
  //   its native lifecycle (float on drag, re-tile on drop). For tiled
  //   windows we therefore touch nothing but centering, and let Hyprland's
  //   own drag controller perform the un-fullscreen and hotspot remap.
  if (maximized) {
    if (!window->isFloating()) {
      // Tiled windows: NEVER float them here (floatWindow /
      // changeFloatingMode), and NEVER place them manually.
      //
      // - A manual placement cannot survive: the tile layout re-places the
      //   window immediately after the un-fullscreen, before the drag can
      //   use it. Restoring the grab point for tiled windows is left to
      //   Hyprland's own drag controller, which un-fullscreens the window
      //   and remaps the hotspot onto the restored geometry.
      // - Forcing the floating state breaks the native tiled drag lifecycle:
      //   the drag is supposed to float the window transiently and re-tile it
      //   on drop; pre-floating it makes the drop leave it floating for good.
      // All that is needed here is to disable centering for the duration of
      // this tiled drag, so the native remap keeps the grabbed point instead
      // of re-centering the window.
      if (!m_bDragCenterOverridden) {
        static const auto DCENTER =
            CConfigValue<Config::BOOL>("binds:drag_center_window");
        if (DCENTER.good() && *DCENTER) {
          m_prevDragCenter = true;
          *DCENTER.ptr() = false;
          m_bDragCenterOverridden = true;
        }
      }
    } else {
      // Floating windows keep their own geometry when un-fullscreened, so the
      // placement below sticks and defines the hotspot that beginDragTarget
      // captures. This is the established, verified behavior: do not disable
      // drag_center_window here (floating restores keep Hyprland's native
      // centering/remap), and do not route floating windows through the tiled
      // path above.
      Fullscreen::controller()->setFullscreenMode(window,
                                                  Fullscreen::FSMODE_NONE);
      // Place the restored window so the grab point stays under the cursor.
      // Native beginDragTarget captures the hotspot from the position at begin
      // time, which can still be the pre-restore one, so place it explicitly.
      auto box = window->layoutTarget()->position();
      const auto reserved = window->getFullWindowReservedArea();
      box.x = cursor.x - box.w * anchor;
      box.y = cursor.y + reserved.topLeft.y - m_grabOffsetY;
      g_layoutManager->setTargetGeom(box, window->layoutTarget());
      window->layoutTarget()->warpPositionSize();
    }
  } else if (!window->isFloating() && !m_bDragCenterOverridden) {
    // Normal (non-maximized) tiled drag: same rule as above — do not float,
    // do not place; just disable centering so the native tiled drag keeps the
    // grabbed point under the cursor and still re-tiles on release.
    //
    // Limitation (documented; do not attempt to compensate again):
    // Hyprland's drag controller maps the grab as a fraction of the window's
    // CONTENT box and clamps that fraction to [0,1]. A press in the titlebar
    // lies above that box, so the vertical fraction is always negative and
    // clamps to 0: the cursor lands on the content's top edge no matter where
    // in the bar the press happened. Offsetting the window before or during
    // the drag cannot survive this clamp (verified empirically with 1x/2x
    // bar-height and per-grab offsets), and floating tiled windows here would
    // break the native float-on-drag / re-tile-on-drop lifecycle. A real fix
    // requires changing the clamp or the reference box in Hyprland's
    // DragController.
    static const auto DCENTER =
        CConfigValue<Config::BOOL>("binds:drag_center_window");
    if (DCENTER.good() && *DCENTER) {
      m_prevDragCenter = true;
      *DCENTER.ptr() = false;
      m_bDragCenterOverridden = true;
    }
  }
  if (!window->isFloating()) {
    // Prepared for Hyprland removing the [0,1] grab clamp in DragController:
    // today the clamp pins a titlebar press to fraction 0, so this shift is
    // inert; once removed, it makes the unclamped fraction map place the
    // grabbed point exactly under the cursor. Mirrors the content-box
    // reference and the 0.8489x float rule; revisit if those change.
    const auto BARH = g_pOmarchyFloatingGlobalState->config.barHeight->value();
    const auto GRAB = std::clamp(m_grabOffsetY, 0.0, static_cast<double>(BARH));
    auto box = window->layoutTarget()->position();
    const double H = box.h;
    const auto MIN = window->layoutTarget()->minSize();
    const double NEWH = std::max(std::floor(H * 0.8489),
                                 MIN ? static_cast<double>(MIN->y) : 0.0);
    const double OFFSET = NEWH > 0.0 ? (BARH - GRAB) * (H / NEWH - 1.0) : 0.0;
    box.y += OFFSET;
    g_layoutManager->setTargetGeom(box, window->layoutTarget());
    window->layoutTarget()->warpPositionSize();
    auto cur = window->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    cur.y += OFFSET;
    window->layoutTarget()->setPositionGlobal(
        CBox{cur, window->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)});
  }
  m_bDragPending = false;
  g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_MOVE);
  m_bDraggingThis = true;
  LOG(Log::DEBUG, "[hyprbars] Dragging initiated on {:x}", (uintptr_t)m_pWindow.lock().get());
  return;
}

void COmarchyFloatingHyprBar::keepTitlebarReachable() {
  // A window dropped with its titlebar under a top bar or off the screen
  // can't be dragged back, so keep the reserved top (border and titlebar)
  // between the top and bottom of the work area.
  const auto window = m_pWindow.lock();
  if (!validMapped(window) || !window->isFloating())
    return;

  auto monitor = State::monitorState()->query().vec(g_pInputManager->getMouseCoordsInternal()).run();
  monitor = monitor ? monitor : window->m_monitor.lock();
  if (!monitor)
    return;

  const auto work = monitor->logicalBoxMinusReserved();
  const auto reserved = window->getFullWindowReservedArea();
  auto box = window->layoutTarget()->position();
  const double top = box.y - reserved.topLeft.y;
  const double reachable = std::clamp(top, work.y, std::max(work.y, work.y + work.h - reserved.topLeft.y));
  if (std::abs(reachable - top) < 0.5)
    return;

  box.y = reachable + reserved.topLeft.y;
  g_layoutManager->setTargetGeom(box, window->layoutTarget());
  LOG(Log::DEBUG, "[hyprbars] Moved {:x} to keep its titlebar reachable", (uintptr_t)window.get());
}

static bool isMinimizeCmd(const std::string &cmd) {
  return cmd.find("window-minimize") != std::string::npos ||
         cmd.find("minimize") != std::string::npos;
}

static bool minimizeButtonVisibleFor(const PHLWINDOW &win) {
  // The dock is reachable from every layout now, so a minimized window can
  // always be restored from it; the minimize button is shown unconditionally,
  // floating and tiled alike.
  return true;
}

static std::vector<size_t> visibleButtonIndices(const PHLWINDOW &win) {
  std::vector<size_t> indices;
  const bool showMinimize = minimizeButtonVisibleFor(win);
  const auto &buttons = g_pOmarchyFloatingGlobalState->buttons;
  for (size_t i = 0; i < buttons.size(); ++i)
    if (!(isMinimizeCmd(buttons[i].cmd) && !showMinimize))
      indices.push_back(i);
  return indices;
}

static std::vector<size_t> fitVisibleButtonIndices(const PHLWINDOW &win,
                                                   float availableWidth) {
  const auto candidates = visibleButtonIndices(win);
  std::vector<size_t> out;
  float remaining = availableWidth;
  for (const size_t i : candidates) {
    const float space =
        g_pOmarchyFloatingGlobalState->buttons[i].size +
        g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
    if (remaining < space)
      break;
    out.push_back(i);
    remaining -= space;
  }
  return out;
}
static float visibleButtonsWidth(const PHLWINDOW &win) {
  float width = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  for (const size_t i : visibleButtonIndices(win))
    width += g_pOmarchyFloatingGlobalState->buttons[i].size +
             g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  return width;
}

bool COmarchyFloatingHyprBar::doButtonPress(Config::INTEGER barPadding, Config::INTEGER barButtonPadding, Config::INTEGER barHeight, Vector2D COORDS,
                                            const bool BUTTONSRIGHT) {
  const auto win = m_pWindow.lock();
  const auto indices =
      fitVisibleButtonIndices(win, assignedBoxGlobal().w - 2.f * barPadding);
  // check if on a button
  const auto BARBUF = Vector2D{(int)assignedBoxGlobal().w, barHeight};
  float offset = barPadding;

  for (const size_t i : indices) {
    auto &b = g_pOmarchyFloatingGlobalState->buttons[i];
    Vector2D currentPos = Vector2D{(BUTTONSRIGHT ? BARBUF.x - b.size - offset : offset), (BARBUF.y - b.size) / 2.0}.floor();

    if (VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size, currentPos.y + b.size)) {
      // hit on close
      Config::Supplementary::executor()->spawn(windowCommand(b.cmd, win));
      return true;
    }

    offset += barButtonPadding + b.size;
  }
  return false;
}

void COmarchyFloatingHyprBar::renderBarTitle(const Vector2D &bufferSize, const float scale) {
  const auto COLORVAL = g_pOmarchyFloatingGlobalState->config.textColor->value();
  const auto SIZE = g_pOmarchyFloatingGlobalState->config.barTextSize->value();
  const auto WEIGHT = g_pOmarchyFloatingGlobalState->config.barTextWeight->value();
  const auto FONT = g_pOmarchyFloatingGlobalState->config.barTextFont->value();
  const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();

  float buttonSizes = visibleButtonsWidth(m_pWindow.lock());

  const int scaledSize = std::round(SIZE * scale);
  const auto scaledButtonsSize = buttonSizes * scale;
  const auto scaledBarPadding = BARPADDING * scale;
  const int paddingTotal = scaledBarPadding * 2 + scaledButtonsSize + (ALIGN != "left" ? scaledButtonsSize : 0) + (iconTexture(scale) ? std::round(iconSpace() * scale) : 0);
  const int maxWidth = std::clamp(static_cast<int>(bufferSize.x - paddingTotal), 0, INT_MAX);

  if (m_szLastTitle.empty() || maxWidth < 1 || scaledSize < 1) {
    m_pTextTex = nullptr;
    return;
  }

  const CHyprColor COLOR = m_bForcedTitleColor.value_or(configColor(COLORVAL));
  m_pTextTex = g_pHyprRenderer->renderText(m_szLastTitle, COLOR, scaledSize, false, FONT, maxWidth, WEIGHT.m_value);
}

// The icon is a little taller than the title's letters and sits a short way
// before them. Both are in logical pixels, and nothing when there is no icon.
float COmarchyFloatingHyprBar::iconSize() {
  if (m_szIcon.empty())
    return 0;
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  return std::clamp<float>(HEIGHT - 12, 12, 20);
}

float COmarchyFloatingHyprBar::iconSpace() {
  const auto SIZE = iconSize();
  return SIZE > 0 ? SIZE + std::round(g_pOmarchyFloatingGlobalState->config.barPadding->value() * 0.6) : 0;
}

SP<Render::ITexture> COmarchyFloatingHyprBar::iconTexture(const float scale) {
  if (m_szIcon.empty())
    return nullptr;

  const auto [slot, fresh] = m_iconTexByScale.try_emplace(static_cast<int>(std::round(scale * 100)));
  // One that failed is left empty; one lost with its context is drawn again.
  if (!fresh && (!slot->second || slot->second->m_texID != 0))
    return slot->second;

  // An SVG is drawn at the size it will show. Any other image loads at its own
  // size, often 256px, and the GPU shrinking that tenfold samples it without
  // filtering into jagged edges, so cairo scales it down first.
  const double PX = std::round(iconSize() * scale);
  if (PX < 1)
    return nullptr;
  Hyprgraphics::CImage image(m_szIcon, Vector2D{PX, PX});
  if (!image.success() || !image.cairoSurface())
    return slot->second;

  const auto SOURCE = image.cairoSurface()->cairo();
  const int  WIDTH  = cairo_image_surface_get_width(SOURCE);
  const int  HEIGHT = cairo_image_surface_get_height(SOURCE);
  if (WIDTH <= 0 || HEIGHT <= 0)
    return nullptr;
  if (WIDTH == PX && HEIGHT == PX) {
    slot->second = g_pHyprRenderer->createTexture(SOURCE);
    return slot->second;
  }

  const auto SCALED = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, PX, PX);
  const auto CAIRO  = cairo_create(SCALED);
  // A non-square image keeps its proportions, centered in the square.
  const double FIT = std::min(PX / WIDTH, PX / HEIGHT);
  cairo_translate(CAIRO, (PX - WIDTH * FIT) / 2.0, (PX - HEIGHT * FIT) / 2.0);
  cairo_scale(CAIRO, FIT, FIT);
  cairo_set_source_surface(CAIRO, SOURCE, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(CAIRO), CAIRO_FILTER_GOOD);
  cairo_paint(CAIRO);
  cairo_destroy(CAIRO);
  cairo_surface_flush(SCALED);

  slot->second = g_pHyprRenderer->createTexture(SCALED);
  cairo_surface_destroy(SCALED);
  return slot->second;
}

// Draws a button's icon when its shape is one the plugin knows, and nothing
// otherwise, which leaves the button to its icon text. Glyphs come from
// whichever font has them, so a set of them never quite shares a box, a
// baseline or a stroke. Drawn, they all sit in one frame with one stroke, laid
// out in whole physical pixels: a tenth of the button for the stroke, half of
// it for the frame.
static SP<Render::ITexture> drawButtonShape(const std::string &shape, const CHyprColor &color, const float buttonSize, const float scale) {
  const bool MINIMIZE = shape == "minimize", MAXIMIZE = shape == "maximize", TILE = shape == "tile", CLOSE = shape == "close";
  if (!MINIMIZE && !MAXIMIZE && !TILE && !CLOSE)
    return nullptr;

  const int SIZE   = std::max(1, static_cast<int>(std::round(buttonSize * scale)));
  const int STROKE = std::max(1, static_cast<int>(std::round(buttonSize * scale / 20.0)));
  int       frame  = std::max(STROKE * 3, static_cast<int>(std::round(buttonSize * scale / 2.0)));
  // The lines through the middle only land on whole pixels in a frame as odd
  // or as even as the stroke.
  if ((frame - STROKE) % 2 != 0)
    frame++;
  const double ORIGIN = std::floor((SIZE - frame) / 2.0);
  const double MIDDLE = ORIGIN + frame / 2.0;

  const auto SURFACE = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SIZE, SIZE);
  const auto CAIRO   = cairo_create(SURFACE);
  cairo_set_source_rgba(CAIRO, color.r, color.g, color.b, color.a);
  cairo_set_line_width(CAIRO, STROKE);

  if (MINIMIZE) {
    cairo_rectangle(CAIRO, ORIGIN, MIDDLE - STROKE / 2.0, frame, STROKE);
    cairo_fill(CAIRO);
  } else if (CLOSE) {
    // Diagonals reach further than a square's sides look to, so the cross is
    // drawn a stroke short of the frame all round.
    const double FROM = ORIGIN + STROKE, TO = ORIGIN + frame - STROKE;
    cairo_set_line_cap(CAIRO, CAIRO_LINE_CAP_SQUARE);
    cairo_move_to(CAIRO, FROM, FROM);
    cairo_line_to(CAIRO, TO, TO);
    cairo_move_to(CAIRO, TO, FROM);
    cairo_line_to(CAIRO, FROM, TO);
    cairo_stroke(CAIRO);
  } else {
    cairo_rectangle(CAIRO, ORIGIN + STROKE / 2.0, ORIGIN + STROKE / 2.0, frame - STROKE, frame - STROKE);
    cairo_stroke(CAIRO);
    if (TILE) {
      // A master pane on the left and two stacked on the right.
      cairo_rectangle(CAIRO, MIDDLE - STROKE / 2.0, ORIGIN, STROKE, frame);
      cairo_rectangle(CAIRO, MIDDLE, MIDDLE - STROKE / 2.0, frame / 2.0, STROKE);
      cairo_fill(CAIRO);
    }
  }

  cairo_destroy(CAIRO);
  cairo_surface_flush(SURFACE);
  const auto TEXTURE = g_pHyprRenderer->createTexture(SURFACE);
  cairo_surface_destroy(SURFACE);
  return TEXTURE;
}

size_t COmarchyFloatingHyprBar::getVisibleButtonCount(Config::INTEGER barButtonPadding, Config::INTEGER barPadding, const Vector2D &bufferSize,
                                                      const float scale) {
  float availableSpace = bufferSize.x - barPadding * scale * 2;
  size_t count = 0;

  for (const auto &button : g_pOmarchyFloatingGlobalState->buttons) {
    const float buttonSpace = (std::max(0.0f, button.size) + barButtonPadding) * scale;
    if (availableSpace >= buttonSpace) {
      count++;
      availableSpace -= buttonSpace;
    } else
      break;
  }

  return count;
}

void COmarchyFloatingHyprBar::renderBarButtons(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto ALIGNBUTTONS = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value();
  const auto INACTIVECOLOR = g_pOmarchyFloatingGlobalState->config.inactiveButtonColor->value();
  const auto BUTTONROUNDING = g_pOmarchyFloatingGlobalState->config.buttonRounding->value();
  const auto BUTTONBORDERSIZE = g_pOmarchyFloatingGlobalState->config.buttonBorderSize->value();
  const auto BUTTONBORDERCOLOR = g_pOmarchyFloatingGlobalState->config.buttonBorderColor->value();

  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";
  // Filter hidden buttons before measuring width so drawing and hit-testing
  // agree on which buttons exist.
  const auto win = m_pWindow.lock();
  const auto visibleIndices =
      fitVisibleButtonIndices(win, barBox->w / scale - 2.f * BARPADDING);

  int offset = BARPADDING * scale;
  for (const size_t i : visibleIndices) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const auto scaledButtonSize = button.size * scale;
    const auto scaledButtonsPad = BARBUTTONPADDING * scale;

    CBox buttonBox = {barBox->x + (BUTTONSRIGHT ? barBox->w - offset - scaledButtonSize : offset), barBox->y + (barBox->h - scaledButtonSize) / 2.0,
                      scaledButtonSize, scaledButtonSize};
    buttonBox.round();

    if (buttonBox.w < 1 || buttonBox.h < 1) {
      offset += scaledButtonsPad + std::max(0.0f, scaledButtonSize);
      continue;
    }

    auto color = button.bgcol;

    if (INACTIVECOLOR > 0)
      color = m_bWindowHasFocus ? color : configColor(INACTIVECOLOR);

    color.a *= a;

    const int maxRounding = std::max(0, static_cast<int>(std::round(scaledButtonSize / 2.0)));
    const int rounding = BUTTONROUNDING < 0 ? maxRounding : std::clamp(static_cast<int>(std::round(BUTTONROUNDING * scale)), 0, maxRounding);
    const int borderSize = std::clamp(static_cast<int>(std::round(BUTTONBORDERSIZE * scale)), 0, maxRounding);

    if (borderSize > 0) {
      auto borderColor = configColor(BUTTONBORDERCOLOR);
      borderColor.a *= a;
      g_pHyprOpenGL->renderRect(ctx, buttonBox, borderColor, {.round = rounding});
      auto face = buttonBox.copy().expand(-borderSize);
      if (face.w > 0 && face.h > 0)
        g_pHyprOpenGL->renderRect(ctx, face, color, {.round = std::max(0, rounding - borderSize)});
    } else
      g_pHyprOpenGL->renderRect(ctx, buttonBox, color, {.round = rounding});

    // A hovered button lifts its face in its own icon color, which follows any theme.
    if (i < 32 && (m_iButtonHoverState & (1u << i))) {
      auto hover = button.userfg ? button.fgcol : (button.bgcol.r + button.bgcol.g + button.bgcol.b < 1) ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);
      hover.a = 0.18 * a;
      g_pHyprOpenGL->renderRect(ctx, buttonBox, hover, {.round = rounding});
    }

    offset += scaledButtonsPad + scaledButtonSize;
  }
}

void COmarchyFloatingHyprBar::renderBarButtonsText(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto ALIGNBUTTONS = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value();
  const auto ICONONHOVER = g_pOmarchyFloatingGlobalState->config.iconOnHover->value();

  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";
  const auto BARBUF = Vector2D{(int)assignedBoxGlobal().w, HEIGHT};
  const auto COORDS = cursorRelativeToBar();
  const bool HOVERVALID = inputIsValid();

  // Same filtered list as renderBarButtons and the press handler: filter
  // hidden buttons first, then fit by width.
  const auto win = m_pWindow.lock();
  const auto visibleIndices =
      fitVisibleButtonIndices(win, barBox->w / scale - 2.f * BARPADDING);

  int offset = BARPADDING * scale;
  float noScaleOffset = BARPADDING;

  for (const size_t i : visibleIndices) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const auto scaledButtonSize = button.size * scale;
    const auto scaledButtonsPad = BARBUTTONPADDING * scale;

    // check if hovering here
    Vector2D currentPos =
        Vector2D{(BUTTONSRIGHT ? BARBUF.x - button.size - noScaleOffset : noScaleOffset), (BARBUF.y - button.size) / 2.0}.floor();
    bool hovering = HOVERVALID && VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + button.size, currentPos.y + button.size);
    noScaleOffset += BARBUTTONPADDING + button.size;

    auto &iconTex = button.iconTex[static_cast<int>(std::round(scale * 100))];
    if ((!iconTex || iconTex->m_texID == 0) && (!button.icon.empty() || !button.shape.empty())) {
      // render icon
      auto fgcol = button.userfg ? button.fgcol : (button.bgcol.r + button.bgcol.g + button.bgcol.b < 1) ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);

      iconTex = drawButtonShape(button.shape, fgcol, button.size, scale);
      const int iconFontSize = static_cast<int>(std::round(button.size * 0.62 * scale));
      if (!iconTex && !button.icon.empty() && iconFontSize >= 1 && scaledButtonSize >= 1)
        iconTex = g_pHyprRenderer->renderText(button.icon, fgcol, iconFontSize, false, "sans", static_cast<int>(std::round(scaledButtonSize)));
    }

    if (iconTex && iconTex->m_texID != 0) {
      const auto iconX =
          barBox->x + (BUTTONSRIGHT ? barBox->width - offset - scaledButtonSize / 2.0 : offset + scaledButtonSize / 2.0) - iconTex->m_size.x / 2.0;
      const auto iconY = barBox->y + barBox->height / 2.0 - iconTex->m_size.y / 2.0;
      CBox pos = {iconX, iconY, iconTex->m_size.x, iconTex->m_size.y};
      pos.round(); // snap to whole pixels, otherwise the icon is sampled at a half-pixel offset and blurs (hyprwm/hyprland-plugins#711)

      if (!ICONONHOVER || (ICONONHOVER && m_iButtonHoverState > 0))
        g_pHyprOpenGL->renderTexture(ctx, iconTex, pos, {.a = a});
    }
    offset += scaledButtonsPad + scaledButtonSize;

    if (i < 32) {
      bool currentBit = (m_iButtonHoverState & (1u << i)) != 0;
      if (hovering != currentBit) {
        m_iButtonHoverState ^= (1u << i);
        // damage to get rid of some artifacts when icons are "hidden"
        damageEntire();
      }
    }
  }
}

void COmarchyFloatingHyprBar::draw(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float &a, const Render::SWindowRenderPresentation &presentation) {
  const auto ENABLED = isEffectivelyShown();

  if (m_bLastEnabledState != ENABLED) {
    m_bLastEnabledState = ENABLED;
    if (!ENABLED)
      clearTopEdgeCursor();
    applyShownGeometry();
  }

  // A window changes its mind about decorations without telling the rules,
  // as a browser does when its title bar setting is flipped.
  if (m_bFollowsDecorationMode && validMapped(m_pWindow) && omarchyWantsServerDecorations(m_pWindow.lock()) != m_bWantsServerDecorations) {
    updateRules();
    damageEntire();
  }

  if (m_hidden || !validMapped(m_pWindow) || !ENABLED)
    return;

  const auto PWINDOW = m_pWindow.lock();

  if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
    return;

  auto data = COmarchyFloatingBarPassElement::SBarData{m_self, a};
  Render::IHyprRenderer::addPassElement(ctx, makeUnique<COmarchyFloatingBarPassElement>(data));
}

void COmarchyFloatingHyprBar::renderPass(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float &a) {
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW || !pMonitor)
    return;

  static auto PENABLEBLURGLOBAL = CConfigValue<Config::BOOL>("decoration:blur:enabled");
  const auto BARCOLOR = g_pOmarchyFloatingGlobalState->config.barColor->value();
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();
  const auto ALIGNBUTTONS = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value();
  const auto ENABLETITLE = g_pOmarchyFloatingGlobalState->config.barTitleEnabled->value();
  const auto ENABLEBLUR = g_pOmarchyFloatingGlobalState->config.barBlur->value();
  const auto INACTIVECOLOR = g_pOmarchyFloatingGlobalState->config.inactiveButtonColor->value();

  if (INACTIVECOLOR > 0) {
    bool currentWindowFocus = PWINDOW == Desktop::focusState()->window();
    m_bWindowHasFocus = currentWindowFocus;
  }

  const auto INACTIVEBAR = g_pOmarchyFloatingGlobalState->config.inactiveBarColor->value();
  const auto baseColor = PWINDOW != Desktop::focusState()->window() && INACTIVEBAR != 0 ? INACTIVEBAR : BARCOLOR;
  const CHyprColor DEST_COLOR = m_bForcedBarColor.value_or(configColor(baseColor));
  if (DEST_COLOR != m_cRealBarColor->goal())
    *m_cRealBarColor = DEST_COLOR;

  CHyprColor color = m_cRealBarColor->value();

  color.a *= a;
  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";
  const bool SHOULDBLUR = ENABLEBLUR && *PENABLEBLURGLOBAL && !ctx.m_renderingSnapshot && color.a < 1.F;

  if (HEIGHT < 1) {
    if (m_iLastHeight != HEIGHT) {
      g_pDecorationPositioner->repositionDeco(this);
      PWINDOW->layoutTarget()->recalc();
      m_iLastHeight = HEIGHT;
    }
    return;
  }

  const auto PWORKSPACE = PWINDOW->m_workspace;
  const auto WORKSPACEOFFSET = PWORKSPACE && !(PWINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED) ? PWORKSPACE->m_renderOffset->value() : Vector2D();

  const auto ROUNDING = PWINDOW->presentation().rounding() + (PRECEDENCE ? 0 : PWINDOW->presentation().borderSize());

  const auto scaledRounding = ROUNDING > 0 ? ROUNDING * pMonitor->m_scale - 2 /* idk why but otherwise it looks bad due to the gaps */ : 0;

  m_seExtents = {{0, HEIGHT}, {}};

  const auto DECOBOX = assignedBoxGlobal();

  const auto BARBUF = DECOBOX.size() * pMonitor->m_scale;

  CBox titleBarBox = {DECOBOX.x - pMonitor->m_position.x, DECOBOX.y - pMonitor->m_position.y, DECOBOX.w,
                      DECOBOX.h + ROUNDING * 3 /* to fill the bottom cuz we can't disable rounding there */};

  titleBarBox.translate(PWINDOW->presentation().floatingOffset()).scale(pMonitor->m_scale).round();

  if (titleBarBox.w < 1 || titleBarBox.h < 1)
    return;

  CBox windowBox;
  if (ROUNDING) {
    // the +1 is a shit garbage temp fix until renderRect supports an alpha matte
    windowBox = {PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x + PWINDOW->presentation().floatingOffset().x - pMonitor->m_position.x + 1,
                 PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y + PWINDOW->presentation().floatingOffset().y - pMonitor->m_position.y + 1,
                 PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x - 2, PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y - 2};

    if (windowBox.w < 1 || windowBox.h < 1)
      return;
  }

  // Hyprland's blur pass disables GL_STENCIL_TEST without restoring it, so
  // blur the backdrop before building the stencil that cuts out the window.
  CBox blurBox = titleBarBox;
  ctx.m_data.renderModif.applyToBox(blurBox);
  CRegion blurDamage;
  SP<Render::ITexture> blurredBG;
  if (SHOULDBLUR && ROUNDING && !ctx.m_data.damage.empty()) {
    blurDamage = ctx.m_data.damage;
    blurDamage.intersect(blurBox);
    if (!blurDamage.empty()) {
      std::optional<Render::SBlurShape> shape;
      if (std::abs(blurBox.rot) < 0.0001F)
        shape = Render::SBlurShape{
            .box           = blurBox,
            .radius        = std::clamp(static_cast<float>(scaledRounding), 0.F, static_cast<float>(std::min(blurBox.w, blurBox.h)) * 0.5F),
            .roundingPower = PWINDOW->presentation().roundingPower(),
        };
      if (const auto blurredFB = g_pHyprRenderer->blurMainFramebuffer(ctx, a, blurDamage, {.patternBox = blurBox, .shape = shape}))
        blurredBG = blurredFB->getTexture();
    }
  }

  g_pHyprOpenGL->scissor(ctx, titleBarBox);

  if (ROUNDING) {
    // Hyprland's stencil pass for blurred surfaces that discard by alpha leaves
    // the write mask at 0, and a masked clear clears nothing: the bar would be
    // cut by whatever stencil that pass left behind.
    glStencilMask(0xFF);
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);

    g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, true);

    glStencilFunc(GL_ALWAYS, 1, -1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);

    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

    windowBox.translate(WORKSPACEOFFSET).scale(pMonitor->m_scale).round();
    g_pHyprOpenGL->renderRect(ctx, windowBox, CHyprColor(0, 0, 0, 0), {.round = static_cast<int>(scaledRounding), .roundingPower = PWINDOW->presentation().roundingPower()});
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glStencilFunc(GL_NOTEQUAL, 1, -1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
  }

  if (blurredBG && blurredBG->m_size.x > 0 && blurredBG->m_size.y > 0) {
    const auto savedRenderModif = ctx.m_data.renderModif;
    ctx.m_data.renderModif = {};
    const Vector2D uvTL = blurBox.pos() / blurredBG->m_size;
    const Vector2D uvBR = (blurBox.pos() + blurBox.size()) / blurredBG->m_size;
    g_pHyprOpenGL->renderTexture(ctx, blurredBG, blurBox,
                                 {
                                     .damage                      = &blurDamage,
                                     .a                           = a,
                                     .round                       = static_cast<int>(scaledRounding),
                                     .roundingPower               = PWINDOW->presentation().roundingPower(),
                                     .allowCustomUV               = true,
                                     .allowDim                    = false,
                                     .noAA                        = false,
                                     .primarySurfaceUVTopLeft     = uvTL,
                                     .primarySurfaceUVBottomRight = uvBR,
                                 });
    ctx.m_data.renderModif = savedRenderModif;
  }

  g_pHyprOpenGL->renderRect(ctx, titleBarBox, color,
                            {.round = static_cast<int>(scaledRounding), .roundingPower = PWINDOW->presentation().roundingPower(), .blur = SHOULDBLUR && !ROUNDING, .blurA = a});

  // The icon and title are rendered at the monitor's scale. A window dragged
  // between monitors of different scales is drawn on each, so one texture is
  // kept per scale; otherwise it shows at the other monitor's size.
  const float visibleButtonsW = visibleButtonsWidth(PWINDOW);
  // The icon takes room from the title, so one coming or going redraws it.
  const std::string icon = g_pOmarchyFloatingGlobalState->config.barAppIcon->value() ? omarchyAppIcon(PWINDOW->metadata().appID()) : "";
  const bool ICONCHANGED = icon != m_szIcon;
  if (ICONCHANGED) {
    m_szIcon = icon;
    m_iconTexByScale.clear();
  }
  const auto ICONTEX = iconTexture(pMonitor->m_scale);

  if (ENABLETITLE) {
    // The app's name is steadier than a window title, which for a web app is often
    // just its domain or the page it is on. Windows no launcher claims keep theirs.
    std::string title = omarchyAppName(PWINDOW->metadata().appID());
    if (title.empty())
      title = PWINDOW->metadata().title();
    if (m_szLastTitle != title || m_bWindowSizeChanged || m_bTitleColorChanged || m_fCachedTitleButtonsWidth != visibleButtonsW || ICONCHANGED) {
      m_titleTexByScale.clear();
      m_fCachedTitleButtonsWidth = visibleButtonsW;
    }
    m_szLastTitle = title;
    auto &tex = m_titleTexByScale[static_cast<int>(std::round(pMonitor->m_scale * 100))];
    if (!tex || tex->m_texID == 0) {
      renderBarTitle(BARBUF, pMonitor->m_scale);
      tex = m_pTextTex;
    }
    m_pTextTex = tex;
  } else {
    m_pTextTex = nullptr;
    m_titleTexByScale.clear();
  }

  if (ROUNDING) {
    // cleanup stencil
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, false);
    glStencilMask(-1);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
  }

  CBox textBox = {titleBarBox.x, titleBarBox.y, BARBUF.x, BARBUF.y};
  const bool SHOWTITLE = ENABLETITLE && m_pTextTex;
  if (SHOWTITLE || ICONTEX) {
    const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
    const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
    const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();

    const float buttonSizes = visibleButtonsWidth(PWINDOW);

    const auto scaledBorderSize = PWINDOW->presentation().borderSize() * pMonitor->m_scale;
    const auto scaledButtonsSize = buttonSizes * pMonitor->m_scale;
    const auto scaledBarPadding = BARPADDING * pMonitor->m_scale;
    const auto scaledIconSize = ICONTEX ? std::round(iconSize() * pMonitor->m_scale) : 0.0;
    const auto scaledIconSpace = ICONTEX ? std::round(iconSpace() * pMonitor->m_scale) : 0.0;
    // The icon and the title are placed as one: left with the icon first, or
    // centered together. With the title off, the icon sits on its own.
    const auto groupWidth = SHOWTITLE ? (m_pTextTex->m_size.x + scaledIconSpace) : scaledIconSize;
    const auto groupOffset = ALIGN == "left" ? std::round(scaledBarPadding + (BUTTONSRIGHT ? 0 : scaledButtonsSize))
                                             : std::round((BARBUF.x - scaledBorderSize) / 2.0 - groupWidth / 2.0);

    if (ICONTEX) {
      const auto availableWidth = BARBUF.x - scaledBarPadding * 2 - scaledButtonsSize - (ALIGN != "left" ? scaledButtonsSize : 0);
      if (availableWidth >= scaledIconSize) {
        CBox iconBox = {textBox.x + groupOffset, textBox.y + std::round((BARBUF.y - scaledIconSize) / 2.0), scaledIconSize, scaledIconSize};
        g_pHyprOpenGL->renderTexture(ctx, ICONTEX, iconBox, {.a = a});
      }
    }

    if (SHOWTITLE) {
      const auto xOffset = groupOffset + scaledIconSpace;
      const auto yOffset = std::round((BARBUF.y - m_pTextTex->m_size.y) / 2.0);
      CBox titleBox = {textBox.x + xOffset, textBox.y + yOffset, m_pTextTex->m_size.x, m_pTextTex->m_size.y};
      g_pHyprOpenGL->renderTexture(ctx, m_pTextTex, titleBox, {.a = a});
    }
  }

  renderBarButtons(ctx, &textBox, pMonitor->m_scale, a);

  g_pHyprOpenGL->scissor(ctx, nullptr);

  renderBarButtonsText(ctx, &textBox, pMonitor->m_scale, a);

  m_bWindowSizeChanged = false;
  m_bTitleColorChanged = false;

  // dynamic updates change the extents
  if (m_iLastHeight != HEIGHT) {
    if (m_iLastHeight != 0) {
      m_iconTexByScale.clear();
      m_titleTexByScale.clear();
    }
    g_pDecorationPositioner->repositionDeco(this);
    PWINDOW->layoutTarget()->recalc();
    m_iLastHeight = HEIGHT;
  }
}

eDecorationType COmarchyFloatingHyprBar::getDecorationType() { return DECORATION_CUSTOM; }

void COmarchyFloatingHyprBar::updateWindow(PHLWINDOW pWindow) {
  updateRules();
  damageEntire();
}

void COmarchyFloatingHyprBar::onConfigReloaded() {
  m_bTitleColorChanged = true;
  m_pTextTex = nullptr;
  m_titleTexByScale.clear();
  m_iconTexByScale.clear();

  g_pDecorationPositioner->repositionDeco(this);

  // Bars start disabled, so the reload that enables them has to make room for
  // them, as a change in m_hidden does.
  const auto ENABLED = isEffectivelyShown();
  if (!ENABLED)
    clearTopEdgeCursor();
  if (m_bLastEnabledState != ENABLED) {
    m_bLastEnabledState = ENABLED;
    if (const auto PWINDOW = m_pWindow.lock(); PWINDOW)
      if (const auto monitor = PWINDOW->m_monitor.lock())
        monitor->m_scheduledRecalc = true;
  }

  damageEntire();
}

void COmarchyFloatingHyprBar::damageEntire() { g_pHyprRenderer->damageBox(assignedBoxGlobal()); }

Vector2D COmarchyFloatingHyprBar::cursorRelativeToBar() { return g_pInputManager->getMouseCoordsInternal() - assignedBoxGlobal().pos(); }

eDecorationLayer COmarchyFloatingHyprBar::getDecorationLayer() { return DECORATION_LAYER_UNDER; }

uint64_t COmarchyFloatingHyprBar::getDecorationFlags() {
  return DECORATION_ALLOWS_MOUSE_INPUT | (g_pOmarchyFloatingGlobalState->config.barPartOfWindow->value() ? DECORATION_PART_OF_MAIN_WINDOW : 0);
}

CBox COmarchyFloatingHyprBar::assignedBoxGlobal() const {
  if (!validMapped(m_pWindow))
    return {};

  CBox box = m_bAssignedBox;
  box.translate(g_pDecorationPositioner->getEdgeDefinedPoint(DECORATION_EDGE_TOP, m_pWindow.lock()));

  const auto PWORKSPACE = m_pWindow->m_workspace;
  const auto WORKSPACEOFFSET = PWORKSPACE && !(m_pWindow->m_state & Desktop::View::WINDOW_STATE_PINNED) ? PWORKSPACE->m_renderOffset->value() : Vector2D();

  return box.translate(WORKSPACEOFFSET);
}

PHLWINDOW COmarchyFloatingHyprBar::getOwner() { return m_pWindow.lock(); }

void COmarchyFloatingHyprBar::updateRules() {
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW)
    return;
  auto prevHidden = m_hidden;
  auto prevForcedTitleColor = m_bForcedTitleColor;

  m_bForcedBarColor = std::nullopt;
  m_bForcedTitleColor = std::nullopt;
  m_hidden = false;

  // no_bar hides the bar outright, or with "csd" only while the window draws
  // its own decorations, so one that asks to be decorated gets a bar.
  m_bFollowsDecorationMode = false;
  if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pOmarchyFloatingGlobalState->nobarRuleIdx)) {
    const auto &NOBAR = PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pOmarchyFloatingGlobalState->nobarRuleIdx)->effect;
    m_bFollowsDecorationMode = NOBAR == "csd";
    m_bWantsServerDecorations = m_bFollowsDecorationMode && omarchyWantsServerDecorations(PWINDOW);
    m_hidden = m_bFollowsDecorationMode ? !m_bWantsServerDecorations : truthy(NOBAR);
  }
  // workspace_tag is an optional restriction across every layout; empty means
  // every window in an enabled layout gets a bar.
  const auto workspaceTag = g_pOmarchyFloatingGlobalState->config.workspaceTag->value();
  if (!workspaceTag.empty())
    m_hidden = m_hidden || !PWINDOW->m_ruleApplicator->m_tagKeeper.isTagged(workspaceTag);
  if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pOmarchyFloatingGlobalState->barColorRuleIdx))
    m_bForcedBarColor = CHyprColor(
        Config::ParserUtils::parseColor(PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pOmarchyFloatingGlobalState->barColorRuleIdx)->effect).value_or(0));
  if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pOmarchyFloatingGlobalState->titleColorRuleIdx))
    m_bForcedTitleColor =
        CHyprColor(Config::ParserUtils::parseColor(PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pOmarchyFloatingGlobalState->titleColorRuleIdx)->effect)
                       .value_or(0));

  if (prevHidden != m_hidden) {
    if (m_hidden)
      clearTopEdgeCursor();
    g_pDecorationPositioner->repositionDeco(this);
    if (const auto monitor = PWINDOW->m_monitor.lock())
      monitor->m_scheduledRecalc = true;
  }
  if (prevForcedTitleColor != m_bForcedTitleColor)
    m_bTitleColorChanged = true;
}

void COmarchyFloatingHyprBar::damageOnButtonHover() {
  const auto BAR = assignedBoxGlobal();
  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();

  // No pointer over the drawn bar: hover can only be "none". Clear any stale
  // highlight without scanning buttons (cheap O(1) check per motion).
  if (m_hidden || BAR.w <= 0 || !BAR.containsPoint(MOUSE)) {
    if (m_iButtonHoverState != 0) {
      m_iButtonHoverState = 0;
      damageEntire();
    }
    return;
  }

  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto ALIGNBUTTONS = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value();
  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";

  const auto COORDS = MOUSE - BAR.pos();
  const float available = BAR.w - 2.f * BARPADDING;

  unsigned int hoverState = 0;
  float offset = BARPADDING;
  const auto &buttons = g_pOmarchyFloatingGlobalState->buttons;
  // Mirror fitVisibleButtonIndices(): visible buttons left-to-right until the
  // bar's width runs out, capped at the 32-button hover bitfield. No vector
  // allocations: this runs on every pointer motion.
  for (size_t i = 0; i < buttons.size() && i < 32; ++i) {
    const auto &b = buttons[i];
    if (isMinimizeCmd(b.cmd) && !minimizeButtonVisibleFor(m_pWindow.lock()))
      continue;
    const float space = b.size + BARBUTTONPADDING;
    if (available - offset < space)
      break;
    Vector2D currentPos =
        Vector2D{(BUTTONSRIGHT ? BAR.w - b.size - offset : offset), (HEIGHT - b.size) / 2.0}.floor();
    if (VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size, currentPos.y + b.size))
      hoverState |= 1u << i;
    offset += space;
  }

  if (hoverState != m_iButtonHoverState) {
    m_iButtonHoverState = hoverState;
    damageEntire();
  }
}
