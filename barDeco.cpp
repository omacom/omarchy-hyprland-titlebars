#include "barDeco.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/helpers/MiscFunctions.hpp>
#include <hyprland/src/desktop/view/window/WindowGroupMembership.hpp>
#include <hyprland/src/desktop/view/Group.hpp>
#include <hyprland/src/desktop/view/window/WindowFullscreenPolicy.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/ipc/s2/S2.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/config/shared/parserUtils/ParserUtils.hpp>
#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/protocols/LayerShell.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/state/MonitorState.hpp>

#include "globals.hpp"
#include "BarPassElement.hpp"
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include "appName.hpp"
#include "decorationMode.hpp"
#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <climits>
#include <ranges>

using namespace Render::GL;

static CHyprColor configColor(Config::INTEGER color) { return CHyprColor{static_cast<uint64_t>(color)}; }

constexpr double CONTROL_HOVER_SIZE = 24;
// Tab controls are drawn at the size of a default window control.
constexpr float CONTROL_SHAPE_SIZE = 20;

static SP<Render::ITexture> drawButtonShape(const std::string &shape, const CHyprColor &color, const float buttonSize, const float scale);

static void renderControlHover(Render::CRenderContext &ctx, const CBox &slot, float scale, CHyprColor color, float alpha) {
  const auto size = std::min({std::round(CONTROL_HOVER_SIZE * scale), slot.w, slot.h});
  CBox hover = {slot.x + (slot.w - size) / 2, slot.y + (slot.h - size) / 2, size, size};
  color.a = 0.18 * alpha;
  g_pHyprOpenGL->renderRect(ctx, hover.round(), color, {});
}

static double titlebarRuleWidth(float scale) {
  return std::max(1.0, std::round(static_cast<double>(scale)));
}

static CHyprColor titlebarRuleColor(CHyprColor color, float alpha) {
  color.a = 0.22F * alpha;
  return color;
}

static void renderTitlebarUnderline(Render::CRenderContext &ctx, const CBox &bar, float scale, CHyprColor color, float alpha,
                                    const std::optional<CBox> &activeTab = std::nullopt) {
  if (bar.w < 1 || bar.h < 1)
    return;

  const auto height = std::min(bar.h, titlebarRuleWidth(scale));
  const auto ruleColor = titlebarRuleColor(color, alpha);
  const auto draw = [&](double left, double right) {
    if (right > left)
      g_pHyprOpenGL->renderRect(ctx, {left, bar.y + bar.h - height, right - left, height}, ruleColor, {});
  };
  const auto right = bar.x + bar.w;
  if (activeTab && activeTab->w > 0) {
    draw(bar.x, std::clamp(activeTab->x, bar.x, right));
    draw(std::clamp(activeTab->x + activeTab->w, bar.x, right), right);
  } else {
    draw(bar.x, right);
  }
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
  m_pMouseMoveCallback = Event::bus()->m_events.input.mouse.move.listen([&](Vector2D c, Event::SCallbackInfo &info) { onMouseMove(c); });

  Animation::mgr()->createAnimation(configColor(g_pOmarchyFloatingGlobalState->config.barColor->value()), m_cRealBarColor,
                                    Config::animationTree()->getAnimationPropertyConfig("border"), pWindow, AVARDAMAGE_NONE);
  m_cRealBarColor->setUpdateCallback([&](auto) { damageEntire(); });
}

COmarchyFloatingHyprBar::~COmarchyFloatingHyprBar() {
  finishTabDrag();
  clearTopEdgeCursor();
  if (g_pOmarchyFloatingGlobalState)
    std::erase(g_pOmarchyFloatingGlobalState->bars, m_self);
}

SDecorationPositioningInfo COmarchyFloatingHyprBar::getPositioningInfo() {
  const auto HEIGHT = std::max<Config::INTEGER>(0, g_pOmarchyFloatingGlobalState->config.barHeight->value());
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();
  const auto PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();

  SDecorationPositioningInfo info;
  info.policy = m_hidden ? DECORATION_POSITION_ABSOLUTE : DECORATION_POSITION_STICKY;
  info.edges = DECORATION_EDGE_TOP;
  info.priority = PRECEDENCE ? 10005 : 5000;
  info.reserved = true;
  info.desiredExtents = {{0, m_hidden || !ENABLED ? 0 : HEIGHT}, {0, 0}};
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
  if (m_hidden || !validMapped(PWINDOW) || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault() ||
      !g_pOmarchyFloatingGlobalState->config.enabled->value() ||
      (PWINDOW->grouping().group() && PWINDOW->grouping().group()->current() != PWINDOW) ||
      Fullscreen::controller()->getFullscreenModes(PWINDOW).internal == Fullscreen::FSMODE_FULLSCREEN)
    return false;

  if (g_pSeatManager->m_seatGrab && (!PWINDOW->wlSurface() || !g_pSeatManager->m_seatGrab->accepts(PWINDOW->wlSurface()->resource())))
    return false;

  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();
  auto PMONITOR = State::monitorState()->query().vec(MOUSE).run();

  if (!PMONITOR)
    return false;

  Desktop::CViewHitTester hitTester{*Desktop::viewState()};

  const auto WINDOWATCURSOR = hitTester.windowAt(MOUSE, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);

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

  if (info.cancelled || !inputIsValid())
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
  // Hovered buttons are highlighted, so redraw when the pointer moves between
  // them, also with hardware cursors.
  damageOnButtonHover();
  updateTopEdgeCursor();

  if (m_pendingTabDrag) {
    constexpr double DETACH_MARGIN = 12;
    if (!m_pendingTabDrag->sourceBar.copy().expand(DETACH_MARGIN).containsPoint(coords))
      detachTab(coords);
    return;
  }

  if (!m_bDragPending || m_bTouchEv || !validMapped(m_pWindow) || m_touchId != 0)
    return;

  m_bDragPending = false;
  handleMovement();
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
    m_bTouchEv = false;
    return;
  }

  if (Desktop::focusState()->window() != PWINDOW)
    Desktop::focusState()->fullWindowFocus(PWINDOW, Desktop::FOCUS_REASON_CLICK);

  if (PWINDOW->isFloating())
    Desktop::windowState()->raise(PWINDOW);

  info.cancelled = true;
  m_bCancelledDown = true;

  if (doButtonPress(BARPADDING, BARBUTTONPADDING, HEIGHT, COORDS, BUTTONSRIGHT) || handleTabPress(COORDS)) {
    m_lastMouseDown = {};
    m_bDragPending = false;
    return;
  }

  if (!ON_DOUBLE_CLICK.empty() &&
      std::chrono::duration_cast<std::chrono::milliseconds>(Time::steadyNow() - m_lastMouseDown).count() < 400 /* Arbitrary delay I found suitable */) {
    Config::Supplementary::executor()->spawn(windowCommand(ON_DOUBLE_CLICK, PWINDOW));
    m_lastMouseDown = {};
    m_bDragPending = false;
  } else {
    m_lastMouseDown = Time::steadyNow();
    m_bDragPending = true;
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
  if (!shape.empty() && (!g_pOmarchyFloatingGlobalState->config.enabled->value() || !inputIsValid()))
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
  m_pendingTabDrag.reset();
  finishTabDrag();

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

  m_bDragPending = false;
  m_bTouchEv = false;
  m_touchId = 0;
  updateTopEdgeCursor();
}

void COmarchyFloatingHyprBar::handleMovement() {
  m_lastMouseDown = {};
  const auto window = m_pWindow.lock();
  const auto cursor = g_pInputManager->getMouseCoordsInternal();
  const auto bar = assignedBoxGlobal();
  const auto anchor = std::clamp((cursor.x - bar.x) / std::max(1.0, bar.w), 0.0, 1.0);
  const auto offset = std::clamp(cursor.y - bar.y, 0.0, std::max(0.0, bar.h));
  const bool maximized = Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED);
  if (maximized)
    Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE);

  if (maximized) {
    auto box = window->layoutTarget()->position();
    const auto reserved = window->getFullWindowReservedArea();
    box.x = cursor.x - box.w * anchor;
    box.y = cursor.y + reserved.topLeft.y - offset;
    g_layoutManager->setTargetGeom(box, window->layoutTarget());
    window->layoutTarget()->warpPositionSize();
  }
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

auto COmarchyFloatingHyprBar::visibleButtons() {
  const auto window = m_pWindow.lock();
  // The window controls belong to a floating window's titlebar. A tiled group
  // keeps only its tab strip, as a tiled window has no titlebar of its own.
  const bool floating = window && window->isFloating();
  return g_pOmarchyFloatingGlobalState->buttons | std::views::filter([floating](const auto &) { return floating; });
}

bool COmarchyFloatingHyprBar::hasTabs() const {
  const auto window = m_pWindow.lock();
  if (!g_pOmarchyFloatingGlobalState->config.groupTabs->value() || !window)
    return false;

  if (window->grouping().group() && window->grouping().group()->size() > 1)
    return true;

  // A tiled window has no titlebar of its own: only a group keeps its tab
  // strip there. A floating window an app can open more of is shown as a
  // single tab with a new-window button; dialogs keep their plain titlebar.
  if (!window->isFloating())
    return false;

  const auto workspace = window->m_workspace;
  const auto traits = window->backend().traits();
  return workspace && workspace->type() != Workspace::eWorkspaceType::SPECIAL && !(window->m_state & Desktop::View::WINDOW_STATE_PINNED) &&
         !traits.modal && !traits.transient && omarchyAppCanLaunch(window->metadata().appID());
}

CBox COmarchyFloatingHyprBar::TabStrip::tab(size_t index) const {
  return {first.x + index * step, first.y, first.w, first.h};
}

CBox COmarchyFloatingHyprBar::TabStrip::close(size_t index) const {
  const auto box = tab(index);
  if (box.w < 29 || box.h < 16)
    return {};
  const double width = std::min(box.h, box.w >= 52 ? CONTROL_HOVER_SIZE : 15.0);
  return {box.x + box.w - width - 3, box.y + (box.h - width) / 2, width, width};
}

COmarchyFloatingHyprBar::TabStrip COmarchyFloatingHyprBar::tabStrip() {
  constexpr double MAX_TAB_WIDTH = 200;
  constexpr double DRAG_SPACE = 36;
  constexpr double ADD_WIDTH = 26;
  const auto &config = g_pOmarchyFloatingGlobalState->config;
  const auto size = assignedBoxGlobal().size();
  const auto padding = config.barPadding->value();
  const auto buttonPadding = config.barButtonPadding->value();
  const auto buttonCount = getVisibleButtonCount(buttonPadding, padding, size, 1);
  double controlsWidth = 0;
  for (const auto &button : visibleButtons() | std::views::take(buttonCount))
    controlsWidth += button.size + buttonPadding;

  const bool buttonsLeft = config.barButtonsAlignment->value() == "left";
  const auto x = buttonsLeft ? controlsWidth + padding : 0.0;
  const auto rightInset = buttonsLeft ? padding : controlsWidth + padding;
  const auto availableWidth = std::max(0.0, size.x - x - rightInset);
  const auto group = m_pWindow->grouping().group();
  const auto tabCount = group ? group->size() : size_t{1};
  const auto addWidth = availableWidth >= 42 && m_pWindow && m_pWindow->isFloating() ? ADD_WIDTH : 0.0;
  const auto dragSpace = std::clamp(availableWidth - addWidth - 36.0 * tabCount, 0.0, DRAG_SPACE);
  const auto tabsWidth = availableWidth - addWidth - dragSpace;
  const auto step = std::min(MAX_TAB_WIDTH, tabsWidth / tabCount);
  const auto gap = std::min(1.0, step / 5.0);
  const auto addHeight = std::min(size.y, ADD_WIDTH);
  const auto end = x + tabCount * step;
  return {{x, 0, step - gap, size.y}, {end, (size.y - addHeight) / 2, addWidth, addHeight},
          step, tabCount, omarchyAppCanLaunch(m_pWindow->metadata().appID())};
}

bool COmarchyFloatingHyprBar::handleTabPress(const Vector2D &coords) {
  if (!hasTabs())
    return false;

  const auto strip = tabStrip();
  if (strip.add.w > 0 && strip.add.containsPoint(coords)) {
    if (strip.canLaunch && !omarchyLaunchWindow(m_pWindow->metadata().appID()))
      HyprlandAPI::addNotification(OMARCHY_FLOATING_PHANDLE, "Could not open a new app window", CHyprColor(0xfff7768e), 3500);
    return true;
  }

  const auto owner = m_pWindow.lock();
  const auto group = owner->grouping().group();
  for (size_t i = 0; i < strip.count; ++i) {
    auto tab = strip.tab(i);
    if (tab.w <= 0 || !tab.containsPoint(coords))
      continue;
    const auto member = group ? group->fromIndex(i) : owner;
    if (!member)
      return true;

    const auto close = strip.close(i);
    if (close.w > 0 && close.containsPoint(coords)) {
      (void)Config::Actions::closeWindow(member);
    } else if (group) {
      if (!m_bTouchEv && group->size() > 1 && !group->locked() && !Desktop::windowState()->groupsLocked())
        m_pendingTabDrag = TabDrag{member, assignedBoxGlobal(), coords - tab.pos()};
      group->setCurrent(member);
      if (member->isFloating())
        Desktop::windowState()->raise(member);
    }
    return true;
  }
  return false;
}

void COmarchyFloatingHyprBar::detachTab(const Vector2D &cursor) {
  const auto drag = *m_pendingTabDrag;
  m_pendingTabDrag.reset();
  const auto member = drag.member.lock();
  const auto owner = m_pWindow.lock();
  if (!validMapped(member) || !owner || !member->grouping().group() || member->grouping().group() != owner->grouping().group() ||
      member->grouping().group()->size() < 2 || member->grouping().group()->locked() || Desktop::windowState()->groupsLocked() ||
      g_layoutManager->dragController()->target())
    return;

  const auto group = member->grouping().group();
  const auto &fullscreen = Fullscreen::controller();
  const auto mode = fullscreen->getFullscreenModes(member).internal;
  if (mode == Fullscreen::FSMODE_FULLSCREEN)
    return;
  const bool maximized = mode == Fullscreen::FSMODE_MAXIMIZED;
  const bool layoutManaged = maximized && fullscreen->layoutManagedFS(member);
  if (maximized)
    fullscreen->setFullscreenMode(member, Fullscreen::FSMODE_NONE);

  group->remove(member);
  (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_ENABLE, member);
  if (maximized && group->current()) {
    member->fullscreenPolicy().setAllowedOverFullscreen(true);
    fullscreen->setFullscreenMode(group->current(), Fullscreen::FSMODE_MAXIMIZED, std::nullopt, layoutManaged);
  }

  const auto target = member->layoutTarget();
  auto box = target->position();
  const auto top = member->getFullWindowReservedArea().topLeft.y;
  box.x = cursor.x - std::clamp(drag.grabOffset.x, 0.0, box.w);
  const auto barHeight = static_cast<double>(g_pOmarchyFloatingGlobalState->config.barHeight->value());
  box.y = cursor.y + top - std::clamp(drag.grabOffset.y, 0.0, barHeight);
  g_layoutManager->setTargetGeom(box, target);
  target->warpPositionSize();

  IPC::Socket2::sock()->postEvent(IPC::Socket2::SEvent{.event = "moveoutofgroup", .data = std::format("{:x}", reinterpret_cast<uintptr_t>(member.get()))});
  g_layoutManager->beginDragTarget(target, MBIND_MOVE);
  if (g_layoutManager->dragController()->target() == target)
    m_detachedTab = member;
}

void COmarchyFloatingHyprBar::finishTabDrag() {
  const auto member = m_detachedTab.lock();
  m_detachedTab.reset();
  if (!member || g_layoutManager->dragController()->target() != member->layoutTarget())
    return;

  // Keep an explicitly detached tab separate when it is dropped over a group.
  // Group rules can no longer be set from a plugin, so undo any merge the drop made.
  g_layoutManager->endDragTarget();
  if (const auto group = member->grouping().group(); group && group->size() > 1) {
    group->remove(member);
    (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_ENABLE, member);
  }
  member->presentation().updateDecorations();
}

void COmarchyFloatingHyprBar::renderTabs(Render::CRenderContext &ctx, const CBox &barBox, float scale, float alpha) {
  const auto group = m_pWindow->grouping().group();
  const auto &config = g_pOmarchyFloatingGlobalState->config;
  const auto textColor = m_bForcedTitleColor.value_or(configColor(config.textColor->value()));
  const int fontSize = std::max(1, static_cast<int>(std::round(config.barTextSize->value() * scale)));
  const auto strip = tabStrip();
  const auto selectedIndex = group ? group->getCurrentIdx() : size_t{0};
  m_tabLabels.resize(strip.count);
  if (!m_tabCloseIcon || scale != m_tabIconScale || m_bTitleColorChanged) {
    m_tabIconScale = scale;
    // Drawn like the window controls' shapes, so they share their frame and stroke.
    m_tabCloseIcon = drawButtonShape("close", textColor, CONTROL_SHAPE_SIZE, scale);
    m_tabAddIcon = drawButtonShape("add", textColor, CONTROL_SHAPE_SIZE, scale);
  }

  const auto place = [&](CBox box) { return box.scale(scale).translate(barBox.pos()).round(); };
  const auto drawControl = [&](const CBox &box, const SP<Render::ITexture> &icon, float opacity, bool hovered) {
    if (hovered)
      renderControlHover(ctx, box, scale, textColor, alpha);
    if (icon && box.w >= icon->m_size.x && box.h >= icon->m_size.y) {
      const auto size = icon->m_size;
      CBox glyph = {box.x + std::round((box.w - size.x) / 2), box.y + std::round((box.h - size.y) / 2), size.x, size.y};
      g_pHyprOpenGL->renderTexture(ctx, icon, glyph, {.a = opacity * alpha});
    }
  };

  if (strip.add.w > 0)
    drawControl(place(strip.add), m_tabAddIcon, strip.canLaunch ? 1.F : 0.32F, strip.canLaunch && m_hoveredTabControl == -1);

  for (size_t i = 0; i < strip.count; ++i) {
    const auto member = group ? group->fromIndex(i) : m_pWindow.lock();
    if (!member)
      continue;

    const auto box = place(strip.tab(i));
    if (box.w < 1 || box.h < 1)
      continue;

    const bool selected = i == selectedIndex;
    if (!selected) {
      auto inactiveFill = textColor;
      inactiveFill.a = 0.09F * alpha;
      g_pHyprOpenGL->renderRect(ctx, box, inactiveFill, {});
    }
    const int inset = std::round(9 * scale);
    const auto close = strip.close(i);
    if (close.w > 0)
      drawControl(place(close), m_tabCloseIcon, selected ? 1.F : 0.68F, m_hoveredTabControl == static_cast<int>(i + 1));

    const int labelWidth = static_cast<int>(box.w - close.w * scale) - 2 * inset;
    if (labelWidth < fontSize)
      continue;

    const auto &title = member->metadata().title().empty() ? member->metadata().appID() : member->metadata().title();
    auto &label = m_tabLabels[i];
    const int baseWeight = config.barTextWeight->value().m_value;
    const int weight = selected ? std::clamp(baseWeight + 200, 700, 1000) : baseWeight;
    if (label.title != title || label.width != labelWidth || label.fontSize != fontSize ||
        label.fontWeight != weight || m_bTitleColorChanged) {
      label = {title, labelWidth, fontSize, weight,
               g_pHyprRenderer->renderText(title, textColor, fontSize, false, config.barTextFont->value(), labelWidth, weight)};
    }

    if (label.texture) {
      const auto size = label.texture->m_size;
      CBox labelBox = {box.x + inset, box.y + std::round((box.h - size.y) / 2), size.x, size.y};
      g_pHyprOpenGL->renderTexture(ctx, label.texture, labelBox, {.a = (selected ? 1.F : 0.68F) * alpha});
    }
  }
  const auto activeBox = place(strip.tab(selectedIndex));
  const auto stroke = titlebarRuleWidth(scale);
  const auto topInset = std::round(7 * scale);
  const auto dividerHeight = barBox.h - topInset - stroke;
  const auto dividerColor = titlebarRuleColor(textColor, alpha);
  const auto drawDivider = [&](double x) {
    if (dividerHeight > 0 && x >= barBox.x && x + stroke <= barBox.x + barBox.w)
      g_pHyprOpenGL->renderRect(ctx, {x, barBox.y + topInset, stroke, dividerHeight}, dividerColor, {});
  };
  if (selectedIndex == 0 && activeBox.w > 0)
    drawDivider(activeBox.x - stroke);
  for (size_t i = 0; i < strip.count; ++i) {
    const auto box = place(strip.tab(i));
    if (box.w < stroke)
      continue;
    if (i == selectedIndex)
      drawDivider(box.x + box.w);
    else if (i + 1 == selectedIndex)
      drawDivider(activeBox.x - stroke);
    else if (i + 1 < strip.count || strip.add.w > 0)
      drawDivider(box.x + box.w - stroke);
  }
  renderTitlebarUnderline(ctx, barBox, scale, textColor, alpha, activeBox);
}

bool COmarchyFloatingHyprBar::doButtonPress(Config::INTEGER barPadding, Config::INTEGER barButtonPadding, Config::INTEGER barHeight, Vector2D COORDS,
                                            const bool BUTTONSRIGHT) {
  // check if on a button
  const auto BARBUF = Vector2D{(int)assignedBoxGlobal().w, barHeight};
  const auto visibleCount = getVisibleButtonCount(barButtonPadding, barPadding, BARBUF, 1.0f);
  float offset = barPadding;

  for (auto &b : visibleButtons() | std::views::take(visibleCount)) {
    Vector2D currentPos = Vector2D{(BUTTONSRIGHT ? BARBUF.x - b.size - offset : offset), (BARBUF.y - b.size) / 2.0}.floor();

    if (VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size, currentPos.y + b.size)) {
      // hit on close
      Config::Supplementary::executor()->spawn(windowCommand(b.cmd, m_pWindow.lock()));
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

  float buttonSizes = BARBUTTONPADDING;
  for (auto &b : visibleButtons()) {
    buttonSizes += b.size + BARBUTTONPADDING;
  }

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
  const bool MINIMIZE = shape == "minimize", MAXIMIZE = shape == "maximize", TILE = shape == "tile", CLOSE = shape == "close",
             ADD = shape == "add";
  if (!MINIMIZE && !MAXIMIZE && !TILE && !CLOSE && !ADD)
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
  } else if (ADD) {
    // A tab strip's new-window sign: the minimize bar crossed by its upright.
    cairo_rectangle(CAIRO, ORIGIN, MIDDLE - STROKE / 2.0, frame, STROKE);
    cairo_rectangle(CAIRO, MIDDLE - STROKE / 2.0, ORIGIN, STROKE, frame);
    cairo_fill(CAIRO);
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

  for (const auto &button : visibleButtons()) {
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
  const auto visibleCount = getVisibleButtonCount(BARBUTTONPADDING, BARPADDING, Vector2D{(int)assignedBoxGlobal().w, 0}, 1.0f);

  float offset = BARPADDING * scale;
  size_t index = 0;
  for (auto &button : visibleButtons() | std::views::take(visibleCount)) {
    const auto i = index++;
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
  const auto visibleCount = getVisibleButtonCount(BARBUTTONPADDING, BARPADDING, BARBUF, 1.0f);
  const auto COORDS = cursorRelativeToBar();
  const bool HOVERVALID = inputIsValid();

  float offset = BARPADDING * scale;
  float noScaleOffset = BARPADDING;

  size_t index = 0;
  for (auto &button : visibleButtons() | std::views::take(visibleCount)) {
    const auto i = index++;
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
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();

  if (m_bLastEnabledState != ENABLED) {
    m_bLastEnabledState = ENABLED;
    if (!ENABLED)
      clearTopEdgeCursor();
    g_pDecorationPositioner->repositionDeco(this);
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

  if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault() ||
      Fullscreen::controller()->getFullscreenModes(PWINDOW).internal == Fullscreen::FSMODE_FULLSCREEN)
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
  // The icon takes room from the title, so one coming or going redraws it.
  const std::string icon = g_pOmarchyFloatingGlobalState->config.barAppIcon->value() ? omarchyAppIcon(PWINDOW->metadata().appID()) : "";
  const bool ICONCHANGED = icon != m_szIcon;
  if (ICONCHANGED) {
    m_szIcon = icon;
    m_iconTexByScale.clear();
  }
  const auto ICONTEX = iconTexture(pMonitor->m_scale);

  const bool tabbed = hasTabs();
  if (ENABLETITLE && !tabbed) {
    // The app's name is steadier than a window title, which for a web app is often
    // just its domain or the page it is on. Windows no launcher claims keep theirs.
    std::string title = omarchyAppName(PWINDOW->metadata().appID());
    if (title.empty())
      title = PWINDOW->metadata().title();
    if (m_szLastTitle != title || m_bWindowSizeChanged || m_bTitleColorChanged || ICONCHANGED)
      m_titleTexByScale.clear();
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
  if (tabbed)
    renderTabs(ctx, textBox, pMonitor->m_scale, a);
  else
    m_tabLabels.clear();
  const bool SHOWTITLE = !tabbed && ENABLETITLE && m_pTextTex;
  const SP<Render::ITexture> SHOWICON = tabbed ? SP<Render::ITexture>{} : ICONTEX;
  if (SHOWTITLE || SHOWICON) {
    const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
    const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
    const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();

    float buttonSizes = BARBUTTONPADDING;
    for (auto &b : visibleButtons()) {
      buttonSizes += b.size + BARBUTTONPADDING;
    }

    const auto scaledBorderSize = PWINDOW->presentation().borderSize() * pMonitor->m_scale;
    const auto scaledButtonsSize = buttonSizes * pMonitor->m_scale;
    const auto scaledBarPadding = BARPADDING * pMonitor->m_scale;
    const auto scaledIconSize = SHOWICON ? std::round(iconSize() * pMonitor->m_scale) : 0.0;
    const auto scaledIconSpace = SHOWICON ? std::round(iconSpace() * pMonitor->m_scale) : 0.0;
    // The icon and the title are placed as one: left with the icon first, or
    // centered together. With the title off, the icon sits on its own.
    const auto groupWidth = SHOWTITLE ? (m_pTextTex->m_size.x + scaledIconSpace) : scaledIconSize;
    const auto groupOffset = ALIGN == "left" ? std::round(scaledBarPadding + (BUTTONSRIGHT ? 0 : scaledButtonsSize))
                                             : std::round((BARBUF.x - scaledBorderSize) / 2.0 - groupWidth / 2.0);

    if (SHOWICON) {
      const auto availableWidth = BARBUF.x - scaledBarPadding * 2 - scaledButtonsSize - (ALIGN != "left" ? scaledButtonsSize : 0);
      if (availableWidth >= scaledIconSize) {
        CBox iconBox = {textBox.x + groupOffset, textBox.y + std::round((BARBUF.y - scaledIconSize) / 2.0), scaledIconSize, scaledIconSize};
        g_pHyprOpenGL->renderTexture(ctx, SHOWICON, iconBox, {.a = a});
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
  m_tabLabels.clear();
  m_tabCloseIcon = nullptr;
  m_tabAddIcon = nullptr;
  if (const auto window = m_pWindow.lock(); window)
    updateRules();

  g_pDecorationPositioner->repositionDeco(this);

  // Bars start disabled, so the reload that enables them has to make room for
  // them, as a change in m_hidden does.
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();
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

CBox COmarchyFloatingHyprBar::assignedBoxGlobal() {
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
  const auto workspaceTag = g_pOmarchyFloatingGlobalState->config.workspaceTag->value();
  if (!workspaceTag.empty() && !hasTabs())
    m_hidden = m_hidden || !PWINDOW->isFloating() || !PWINDOW->m_ruleApplicator->m_tagKeeper.isTagged(workspaceTag);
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
  if (m_hidden || !g_pOmarchyFloatingGlobalState->config.enabled->value() || !inputIsValid()) {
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

  const auto BARBUF = Vector2D{(int)assignedBoxGlobal().w, HEIGHT};
  const auto visibleCount = getVisibleButtonCount(BARBUTTONPADDING, BARPADDING, BARBUF, 1.0f);
  float offset = BARPADDING;

  const auto COORDS = cursorRelativeToBar();

  unsigned int hoverState = 0;
  size_t index = 0;
  for (const auto &b : visibleButtons() | std::views::take(visibleCount)) {
    const auto i = index++;
    Vector2D currentPos = Vector2D{(BUTTONSRIGHT ? BARBUF.x - b.size - offset : offset), (BARBUF.y - b.size) / 2.0}.floor();

    if (i < 32 && VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size, currentPos.y + b.size))
      hoverState |= 1u << i;

    offset += BARBUTTONPADDING + b.size;
  }

  int tabControl = 0;
  if (!m_hidden && validMapped(m_pWindow) && !m_pWindow->isHidden() && hasTabs()) {
    const auto strip = tabStrip();
    if (strip.canLaunch && strip.add.w > 0 && strip.add.containsPoint(COORDS))
      tabControl = -1;
    else {
      for (size_t i = 0; i < strip.count; ++i) {
        const auto box = strip.close(i);
        if (box.w > 0 && box.containsPoint(COORDS)) {
          tabControl = static_cast<int>(i + 1);
          break;
        }
      }
    }
  }

  if (hoverState != m_iButtonHoverState || tabControl != m_hoveredTabControl) {
    m_iButtonHoverState = hoverState;
    m_hoveredTabControl = tabControl;
    damageEntire();
  }
}
