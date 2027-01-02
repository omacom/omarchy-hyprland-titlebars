#include "barDeco.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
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
#include "appColor.hpp"
#include "appName.hpp"
#include "decorationMode.hpp"
#include "images.hpp"
#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <arpa/inet.h>
#include <climits>
#include <cmath>
#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <iterator>

using namespace Render::GL;

static CHyprColor configColor(Config::INTEGER color) { return CHyprColor{static_cast<uint64_t>(color)}; }

// The title color the config asks for, which a window without focus can have
// its own of.
static CHyprColor configTitleColor(const bool focused) {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  const auto INACTIVE = configColor(CONFIG.inactiveTextColor->value());
  return !focused && INACTIVE.a > 0 ? INACTIVE : configColor(CONFIG.textColor->value());
}

// WCAG relative luminance and contrast ratio, for keeping the title legible
// on a bar colored like the app.
static double relativeLuminance(const CHyprColor &c) {
  const auto LINEAR = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
  return 0.2126 * LINEAR(c.r) + 0.7152 * LINEAR(c.g) + 0.0722 * LINEAR(c.b);
}

static double contrastRatio(const CHyprColor &a, const CHyprColor &b) {
  const double LA = relativeLuminance(a), LB = relativeLuminance(b);
  return (std::max(LA, LB) + 0.05) / (std::min(LA, LB) + 0.05);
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

  // Redraws the bar once a held back look at the app's color is due.
  m_appColorTimer = makeShared<CEventLoopTimer>(std::nullopt, [this](SP<CEventLoopTimer>, void *) { damageEntire(); }, nullptr);
  g_pEventLoopManager->addTimer(m_appColorTimer);
}

COmarchyFloatingHyprBar::~COmarchyFloatingHyprBar() {
  if (g_pEventLoopManager && m_appColorTimer)
    g_pEventLoopManager->removeTimer(m_appColorTimer);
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
  if (m_hidden || !validMapped(PWINDOW) || !g_pOmarchyFloatingGlobalState->config.enabled->value())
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
  // Hovered buttons are highlighted, so redraw when the pointer moves between
  // them, also with hardware cursors.
  damageOnButtonHover();
  updateTopEdgeCursor();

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
  const auto ON_DOUBLE_CLICK = g_pOmarchyFloatingGlobalState->config.onDoubleClick->value();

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

  if (doButtonPress(COORDS))
    return;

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

// Where every button goes, which drawing, hovering, clicking and the title all
// read, so they can't disagree. Buttons run inward from their own side in the
// order they were added, and share the bar's width: from the first that no
// longer fits, none are visible. The room each side takes from the title counts
// them all.
COmarchyFloatingHyprBar::SButtonLayout COmarchyFloatingHyprBar::buttonLayout() {
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
  const auto BARBUTTONPADDING = g_pOmarchyFloatingGlobalState->config.barButtonPadding->value();
  const bool BUTTONSRIGHT = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value() != "left";

  SButtonLayout layout;
  layout.barWidth = (int)assignedBoxGlobal().w;
  (BUTTONSRIGHT ? layout.rightRoom : layout.leftRoom) = BARBUTTONPADDING;

  float left = BARPADDING, right = BARPADDING;
  float available = layout.barWidth - BARPADDING * 2;
  bool fits = true;

  for (const auto &button : g_pOmarchyFloatingGlobalState->buttons) {
    const bool RIGHT = button.align.empty() ? BUTTONSRIGHT : button.align == "right";
    const float SPACE = std::max(0.0f, button.size) + BARBUTTONPADDING;

    fits = fits && available >= SPACE;
    available -= SPACE;

    float &offset = RIGHT ? right : left;
    if (fits)
      layout.visible.push_back({.right = RIGHT, .offset = offset, .size = button.size});
    offset += SPACE;

    float &room = RIGHT ? layout.rightRoom : layout.leftRoom;
    if (room == 0)
      room = BARBUTTONPADDING;
    room += SPACE;
  }

  return layout;
}

// The visible button at a point of the bar, or -1.
int COmarchyFloatingHyprBar::buttonAt(const SButtonLayout &layout, const Vector2D &coords) {
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();

  for (size_t i = 0; i < layout.visible.size(); ++i) {
    const auto &spot = layout.visible[i];
    const auto pos = Vector2D{spot.x(layout.barWidth, 1.0f), (HEIGHT - spot.size) / 2.0}.floor();
    if (VECINRECT(coords, pos.x, pos.y, pos.x + spot.size, pos.y + spot.size))
      return i;
  }

  return -1;
}

bool COmarchyFloatingHyprBar::doButtonPress(const Vector2D &coords) {
  const int HIT = buttonAt(buttonLayout(), coords);
  if (HIT < 0)
    return false;

  Config::Supplementary::executor()->spawn(windowCommand(g_pOmarchyFloatingGlobalState->buttons[HIT].cmd, m_pWindow.lock()));
  return true;
}

void COmarchyFloatingHyprBar::renderBarTitle(const Vector2D &bufferSize, const float scale) {
  const auto SIZE = g_pOmarchyFloatingGlobalState->config.barTextSize->value();
  const auto WEIGHT = g_pOmarchyFloatingGlobalState->config.barTextWeight->value();
  const auto FONT = g_pOmarchyFloatingGlobalState->config.barTextFont->value();
  const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();

  const int scaledSize = std::round(SIZE * scale);
  const auto scaledButtonsSize = buttonLayout().titleRoom(ALIGN == "left") * scale;
  const auto scaledBarPadding = BARPADDING * scale;
  const int paddingTotal = scaledBarPadding * 2 + scaledButtonsSize + (iconTexture(scale) ? std::round(iconSpace() * scale) : 0);
  const int maxWidth = std::clamp(static_cast<int>(bufferSize.x - paddingTotal), 0, INT_MAX);

  if (m_szLastTitle.empty() || maxWidth < 1 || scaledSize < 1) {
    m_pTextTex = nullptr;
    return;
  }

  // On a plate the title reads against that, in the color picked to go with it.
  const bool PLATED = configColor(g_pOmarchyFloatingGlobalState->config.barTextPlate->value()).a >= 0.5;
  const CHyprColor CONFIGURED = configTitleColor(m_bTitleFocused);
  const CHyprColor COLOR = m_bForcedTitleColor.value_or(PLATED ? CONFIGURED : m_contrastTextColor.value_or(CONFIGURED));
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

// More than any icon or bar needs, and little enough to read while drawing.
static constexpr off_t MAX_IMAGE_BYTES = 8 << 20;
static constexpr uint32_t MAX_PNG_SIDE = 4096;

// The bytes of an image, or nothing when they aren't there to decode: a regular
// file, as reading a FIFO would hang the compositor, and not enormous, on disk
// or once a PNG is unpacked.
static std::string readImage(const std::string &path) {
  const Hyprutils::OS::CFileDescriptor FD{open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
  struct stat info;
  if (!FD.isValid() || fstat(FD.get(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > MAX_IMAGE_BYTES)
    return "";

  std::string bytes(info.st_size, '\0');
  if (read(FD.get(), bytes.data(), bytes.size()) != info.st_size)
    return "";

  // A PNG starts with its signature, a chunk's length and name, and its size.
  if (bytes.starts_with("\x89PNG")) {
    const auto side = [&](const size_t at) {
      uint32_t value = UINT32_MAX;
      if (bytes.size() >= at + sizeof(value))
        std::memcpy(&value, bytes.data() + at, sizeof(value));
      return ntohl(value);
    };
    if (side(16) > MAX_PNG_SIDE || side(20) > MAX_PNG_SIDE)
      return "";
  }
  return bytes;
}

// An SVG that fills whatever size it is drawn at, where it would otherwise keep
// its proportions and leave the rest of the bar bare.
static std::string stretchedSVG(std::string svg) {
  const auto TAG = svg.find("<svg");
  const auto END = TAG == std::string::npos ? TAG : svg.find('>', TAG);
  if (END == std::string::npos)
    return "";

  constexpr std::string_view ATTRIBUTE = "preserveAspectRatio";
  if (const auto AT = svg.find(ATTRIBUTE, TAG); AT < END) {
    const auto OPEN = svg.find_first_of("\"'", AT);
    const auto CLOSE = OPEN < END ? svg.find(svg[OPEN], OPEN + 1) : std::string::npos;
    if (CLOSE == std::string::npos)
      return "";
    svg.erase(AT, CLOSE + 1 - AT);
  }

  svg.insert(TAG + 4, " preserveAspectRatio=\"none\"");
  return svg;
}

SP<Render::ITexture> omarchyCreateTexture(cairo_surface_t *surface) {
  const auto TEXTURE = g_pHyprRenderer->createTexture(surface);
  if (!TEXTURE)
    return nullptr;

  const auto FORMAT = cairo_image_surface_get_format(surface);
  bool       opaque = FORMAT == CAIRO_FORMAT_ARGB32 || FORMAT == CAIRO_FORMAT_RGB24;
  if (FORMAT == CAIRO_FORMAT_ARGB32) {
    const int WIDTH = cairo_image_surface_get_width(surface);
    for (int y = 0; opaque && y < cairo_image_surface_get_height(surface); ++y) {
      const auto ROW = reinterpret_cast<const uint32_t *>(cairo_image_surface_get_data(surface) + y * cairo_image_surface_get_stride(surface));
      opaque         = std::all_of(ROW, ROW + WIDTH, [](const uint32_t pixel) { return pixel >> 24 == 0xFF; });
    }
  }
  TEXTURE->m_opaque = opaque;
  return TEXTURE;
}

// Loads an image file at a size in physical pixels, or nothing when it won't
// load. It keeps its proportions, centered, unless stretched. An SVG is drawn
// at the size it will show. Any other image loads at its own size, often 256px,
// and the GPU shrinking that tenfold samples it without filtering into jagged
// edges, so cairo scales it down first.
cairo_surface_t *omarchyLoadSurface(const std::string &path, const int width, const int height, const bool stretch) {
  if (width < 1 || height < 1)
    return nullptr;

  auto       bytes = readImage(path);
  const bool SVG = path.ends_with(".svg");
  if (SVG && stretch)
    bytes = stretchedSVG(std::move(bytes));
  if (bytes.empty())
    return nullptr;

  const auto IMAGE = makeUnique<Hyprgraphics::CImage>(std::span{reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()},
                                                      SVG ? Hyprgraphics::IMAGE_FORMAT_SVG : Hyprgraphics::IMAGE_FORMAT_AUTO, Vector2D{width, height});
  if (!IMAGE->success() || !IMAGE->cairoSurface())
    return nullptr;

  const auto SOURCE = IMAGE->cairoSurface()->cairo();
  const int  SOURCEW = cairo_image_surface_get_width(SOURCE);
  const int  SOURCEH = cairo_image_surface_get_height(SOURCE);
  if (SOURCEW <= 0 || SOURCEH <= 0)
    return nullptr;
  if (SOURCEW == width && SOURCEH == height)
    return cairo_surface_reference(SOURCE);

  const auto SCALED = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  // Cairo won't make one past 32767 pixels, as an enormous bar_height asks for.
  if (cairo_surface_status(SCALED) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(SCALED);
    return nullptr;
  }
  const auto CAIRO  = cairo_create(SCALED);
  double     scaleX = double(width) / SOURCEW, scaleY = double(height) / SOURCEH;
  if (!stretch)
    scaleX = scaleY = std::min(scaleX, scaleY);
  cairo_translate(CAIRO, (width - SOURCEW * scaleX) / 2.0, (height - SOURCEH * scaleY) / 2.0);
  cairo_scale(CAIRO, scaleX, scaleY);
  cairo_set_source_surface(CAIRO, SOURCE, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(CAIRO), CAIRO_FILTER_GOOD);
  // Stretched, the edges reach the bar's own rather than fade out over them.
  if (stretch)
    cairo_pattern_set_extend(cairo_get_source(CAIRO), CAIRO_EXTEND_PAD);
  cairo_paint(CAIRO);
  cairo_destroy(CAIRO);
  cairo_surface_flush(SCALED);

  return SCALED;
}

static SP<Render::ITexture> loadImage(const std::string &path, const int width, const int height, const bool stretch) {
  const auto SURFACE = omarchyLoadSurface(path, width, height, stretch);
  if (!SURFACE)
    return nullptr;
  const auto TEXTURE = omarchyCreateTexture(SURFACE);
  cairo_surface_destroy(SURFACE);
  return TEXTURE;
}

SP<Render::ITexture> COmarchyFloatingHyprBar::iconTexture(const float scale) {
  if (m_szIcon.empty())
    return nullptr;

  const auto [slot, fresh] = m_iconTexByScale.try_emplace(static_cast<int>(std::round(scale * 100)));
  // One that failed is left empty; one lost with its context is drawn again.
  if (!fresh && (!slot->second || slot->second->m_texID != 0))
    return slot->second;

  const int PX = std::round(iconSize() * scale);
  slot->second = loadImage(m_szIcon, PX, PX, false);
  return slot->second;
}

// An image from the config, kept for every bar until the next reload. One that
// won't load is remembered as nothing, so it is tried once.
static SP<Render::ITexture> configImage(const std::string &path, const int width, const int height, const bool stretch) {
  if (path.empty())
    return nullptr;

  const auto [slot, fresh] = g_pOmarchyFloatingGlobalState->images.try_emplace(std::format("{}x{}{}:{}", width, height, stretch ? "s" : "", path));
  if (fresh || (slot->second && slot->second->m_texID == 0))
    slot->second = loadImage(path, width, height, stretch);
  return slot->second;
}

// The bar's image is drawn once per height and stretched to each bar's width,
// so resizing a window draws nothing new.
static constexpr int BAR_IMAGE_WIDTH = 1024;

static SP<Render::ITexture> barImage(const bool focused, const int height) {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  if (!focused)
    if (const auto INACTIVE = configImage(CONFIG.barImageInactive->value(), BAR_IMAGE_WIDTH, height, true))
      return INACTIVE;
  return configImage(CONFIG.barImage->value(), BAR_IMAGE_WIDTH, height, true);
}

struct SButtonImage {
  SP<Render::ITexture> texture;
  // Drawn for hovering, so it takes no tint.
  bool hover = false;
};

static SButtonImage buttonImage(const SOmarchyFloatingHyprButton &button, const bool focused, const bool hovered, const float scale) {
  const int PX = std::round(button.size * scale);
  if (hovered)
    if (const auto HOVER = configImage(button.imageHover, PX, PX, false))
      return {HOVER, true};
  if (!focused)
    if (const auto INACTIVE = configImage(button.imageInactive, PX, PX, false))
      return {INACTIVE};
  return {configImage(button.image, PX, PX, false)};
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

// A button whose face is mostly see-through shows the bar behind its icon, so
// its icon follows the title when the title had to change color to read on
// the app's. A button with a face of its own keeps an icon that reads on it.
bool COmarchyFloatingHyprBar::buttonFollowsContrast(const SOmarchyFloatingHyprButton &button) {
  return m_contrastTextColor && button.bgcol.a < 0.5;
}

// A button's icon is drawn in its own color, or in black or white against its
// face, unless it sits on the bar and the title had to change color.
CHyprColor COmarchyFloatingHyprBar::buttonIconColor(const SOmarchyFloatingHyprButton &button) {
  if (buttonFollowsContrast(button))
    return *m_contrastTextColor;
  if (button.userfg)
    return button.fgcol;
  return button.bgcol.r + button.bgcol.g + button.bgcol.b < 1 ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);
}

void COmarchyFloatingHyprBar::renderBarButtons(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto INACTIVECOLOR = g_pOmarchyFloatingGlobalState->config.inactiveButtonColor->value();
  const auto BUTTONROUNDING = g_pOmarchyFloatingGlobalState->config.buttonRounding->value();
  const auto BUTTONBORDERSIZE = g_pOmarchyFloatingGlobalState->config.buttonBorderSize->value();
  const auto BUTTONBORDERCOLOR = g_pOmarchyFloatingGlobalState->config.buttonBorderColor->value();

  const auto LAYOUT = buttonLayout();
  const bool FOCUSED = m_pWindow.lock() == Desktop::focusState()->window();

  for (size_t i = 0; i < LAYOUT.visible.size(); ++i) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const auto scaledButtonSize = button.size * scale;
    const bool HOVERED = i < 32 && (m_iButtonHoverState & (1u << i));

    CBox buttonBox = {barBox->x + LAYOUT.visible[i].x(barBox->w, scale), barBox->y + (barBox->h - scaledButtonSize) / 2.0, scaledButtonSize, scaledButtonSize};
    buttonBox.round();

    if (buttonBox.w < 1 || buttonBox.h < 1)
      continue;

    const auto IMAGE = buttonImage(button, FOCUSED, HOVERED, scale);

    auto color = button.bgcol;

    if (INACTIVECOLOR > 0)
      color = m_bWindowHasFocus ? color : configColor(INACTIVECOLOR);

    color.a *= a;

    const int maxRounding = std::max(0, static_cast<int>(std::round(scaledButtonSize / 2.0)));
    const int rounding = BUTTONROUNDING < 0 ? maxRounding : std::clamp(static_cast<int>(std::round(BUTTONROUNDING * scale)), 0, maxRounding);
    const int borderSize = std::clamp(static_cast<int>(std::round(BUTTONBORDERSIZE * scale)), 0, maxRounding);

    if (IMAGE.texture)
      g_pHyprOpenGL->renderTexture(ctx, IMAGE.texture, buttonBox, {.a = a});
    else if (borderSize > 0) {
      auto borderColor = configColor(BUTTONBORDERCOLOR);
      borderColor.a *= a;
      g_pHyprOpenGL->renderRect(ctx, buttonBox, borderColor, {.round = rounding});
      auto face = buttonBox.copy().expand(-borderSize);
      if (face.w > 0 && face.h > 0)
        g_pHyprOpenGL->renderRect(ctx, face, color, {.round = std::max(0, rounding - borderSize)});
    } else
      g_pHyprOpenGL->renderRect(ctx, buttonBox, color, {.round = rounding});

    // A hovered button lifts its face in its own icon color, which follows any theme.
    if (HOVERED && !IMAGE.hover) {
      auto hover = buttonIconColor(button);
      hover.a = 0.18 * a;
      g_pHyprOpenGL->renderRect(ctx, buttonBox, hover, {.round = rounding});
    }
  }
}

void COmarchyFloatingHyprBar::renderBarButtonsText(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto ICONONHOVER = g_pOmarchyFloatingGlobalState->config.iconOnHover->value();

  const auto LAYOUT = buttonLayout();
  const bool FOCUSED = m_pWindow.lock() == Desktop::focusState()->window();
  const int HOVERING = inputIsValid() ? buttonAt(LAYOUT, cursorRelativeToBar()) : -1;

  for (size_t i = 0; i < LAYOUT.visible.size(); ++i) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const auto scaledButtonSize = button.size * scale;
    const bool hovering = HOVERING == static_cast<int>(i);
    // Its image is the whole button.
    const bool IMAGED = !!buttonImage(button, FOCUSED, i < 32 && (m_iButtonHoverState & (1u << i)), scale).texture;

    const int SCALEKEY = static_cast<int>(std::round(scale * 100));
    auto &iconTex = buttonFollowsContrast(button) ? m_contrastIconTex[{i, SCALEKEY}] : button.iconTex[SCALEKEY];
    if (!IMAGED && (!iconTex || iconTex->m_texID == 0) && (!button.icon.empty() || !button.shape.empty())) {
      // render icon
      const auto fgcol = buttonIconColor(button);

      iconTex = drawButtonShape(button.shape, fgcol, button.size, scale);
      const int iconFontSize = static_cast<int>(std::round(button.size * 0.62 * scale));
      if (!iconTex && !button.icon.empty() && iconFontSize >= 1 && scaledButtonSize >= 1)
        iconTex = g_pHyprRenderer->renderText(button.icon, fgcol, iconFontSize, false, "sans", static_cast<int>(std::round(scaledButtonSize)));
    }

    if (!IMAGED && iconTex && iconTex->m_texID != 0) {
      const auto iconX = barBox->x + LAYOUT.visible[i].x(barBox->width, scale) + scaledButtonSize / 2.0 - iconTex->m_size.x / 2.0;
      const auto iconY = barBox->y + barBox->height / 2.0 - iconTex->m_size.y / 2.0;
      CBox pos = {iconX, iconY, iconTex->m_size.x, iconTex->m_size.y};
      pos.round(); // snap to whole pixels, otherwise the icon is sampled at a half-pixel offset and blurs (hyprwm/hyprland-plugins#711)

      if (!ICONONHOVER || (ICONONHOVER && m_iButtonHoverState > 0))
        g_pHyprOpenGL->renderTexture(ctx, iconTex, pos, {.a = a});
    }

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

  if (m_hidden || !validMapped(m_pWindow) || !ENABLED || !pMonitor)
    return;

  const auto PWINDOW = m_pWindow.lock();

  if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
    return;

  // A bar with an image is the theme's, colors and all, so the app's color
  // stands back from it. Settled before the color is sampled, so an image that
  // goes gives way to the app's color in the same frame.
  m_bImaged = !!barImage(PWINDOW == Desktop::focusState()->window(), static_cast<int>(std::round(assignedBoxGlobal().h * pMonitor->m_scale)));
  sampleAppColor();

  auto data = COmarchyFloatingBarPassElement::SBarData{m_self, a, presentation.fadeAlpha};
  Render::IHyprRenderer::addPassElement(ctx, makeUnique<COmarchyFloatingBarPassElement>(data));
}

// Follows the color along the top of the window's content, looking again
// whenever the app hands over a new frame. Reading it back waits for the GPU
// to catch up, so that is a few times a second at most, except for a moment
// after the window gains or loses focus: an app that recolors itself for that
// is followed frame by frame as it repaints.
void COmarchyFloatingHyprBar::sampleAppColor() {
  const auto PWINDOW = m_pWindow.lock();
  std::optional<SOmarchyAppPixel> pixel;
  // A bar_color rule or an image decides the bar's look, so the app's is not read back at all.
  if (PWINDOW && g_pOmarchyFloatingGlobalState->config.barColorFromApp->value() && !m_bForcedBarColor && !m_bImaged) {
    if (const auto SURFACE = PWINDOW->backend().surface(); SURFACE != m_appSurface.lock()) {
      m_appSurface       = SURFACE;
      m_appSurfaceCommit = SURFACE ? SURFACE->m_events.commit.listen([this] { m_appColorStale = true; }) : nullptr;
      m_appColorStale    = true;
    }

    const auto NOW = Time::steadyNow();
    if (const bool FOCUSED = PWINDOW == Desktop::focusState()->window(); FOCUSED != m_appColorFocused) {
      m_appColorFocused = FOCUSED;
      m_lastFocusChange = NOW;
    }

    if (!m_appColorStale)
      return;

    const bool RECOLORING = NOW - m_lastFocusChange < std::chrono::seconds(1);
    if (const auto DUE = m_lastAppColorSample + std::chrono::milliseconds(250); !RECOLORING && NOW < DUE) {
      m_appColorTimer->updateTimeout(DUE - NOW);
      return;
    }

    if (m_appColorTimer)
      m_appColorTimer->updateTimeout(std::nullopt);
    m_appColorStale      = false;
    m_lastAppColorSample = NOW;
    pixel                = omarchyAppPixel(PWINDOW);
  } else {
    m_appSurfaceCommit.reset();
    m_appSurface.reset();
    if (m_appColorTimer)
      m_appColorTimer->updateTimeout(std::nullopt);
    m_appColorStale = true;
  }

  if (pixel == m_appPixel)
    return;

  m_appPixel    = pixel;
  m_appPixelTex = nullptr;
  damageEntire();
}

std::optional<CHyprColor> COmarchyFloatingHyprBar::appColor() {
  if (!m_appPixel || m_bForcedBarColor || m_bImaged)
    return std::nullopt;
  return m_appPixel->color();
}

bool COmarchyFloatingHyprBar::blursLikeWindow() {
  const auto PWINDOW = m_pWindow.lock();
  return PWINDOW && appColor() && PWINDOW->shouldBlur();
}

bool COmarchyFloatingHyprBar::shouldBlur(const CHyprColor &color) {
  static auto PENABLEBLURGLOBAL = CConfigValue<Config::BOOL>("decoration:blur:enabled");
  return (g_pOmarchyFloatingGlobalState->config.barBlur->value() || blursLikeWindow()) && *PENABLEBLURGLOBAL && color.a < 1.F;
}

// Hyprland rounds all four of a window's corners, also the two that meet the
// bar. What the window itself has there goes behind them, so it runs square up
// to the bar whatever color it is. The stencil keeps this out of the window.
void COmarchyFloatingHyprBar::squareTopCorners(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float a, const double rounding) {
  const auto PWINDOW = m_pWindow.lock();
  const auto SURFACE = PWINDOW->resource();
  const auto PWORKSPACE = PWINDOW->m_workspace;
  const auto OFFSET = PWORKSPACE && !(PWINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED) ? PWORKSPACE->m_renderOffset->value() : Vector2D();
  const auto POS = PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) + PWINDOW->presentation().floatingOffset() + OFFSET - pMonitor->m_position;
  const auto SIZE = PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

  CRegion corners;
  for (const double X : {POS.x, POS.x + SIZE.x - rounding}) {
    CBox corner = CBox{X, POS.y, rounding, rounding}.scale(pMonitor->m_scale).round();
    ctx.m_data.renderModif.applyToBox(corner);
    corners.add(corner);
  }
  CRegion damage = ctx.m_data.damage;
  damage.intersect(corners);
  if (damage.empty())
    return;

  // Where the window lies in its surface, which has any shadow of its own
  // around it, and the size it is stretched to while it is being resized.
  const bool X11 = PWINDOW->backend().isX11();
  CBox client = X11 ? CBox{{}, SURFACE->m_current.size} : PWINDOW->backend().geometry().box;
  if (client.w < 1 || client.h < 1)
    client = {{}, SURFACE->m_current.size};
  if (client.w < 1 || client.h < 1)
    return;
  const Vector2D STRETCH = SIZE / client.size();

  SURFACE->breadthfirst(
      [&](SP<CWLSurfaceResource> surface, const Vector2D &offset, void *) {
        const auto &STATE = surface->m_current;
        if (!STATE.texture || STATE.size.x < 1 || STATE.size.y < 1)
          return;
        Render::GL::CHyprOpenGLImpl::STextureRenderData data{.damage = &damage, .a = a, .allowCustomUV = true, .primarySurfaceUVTopLeft = {0, 0}, .primarySurfaceUVBottomRight = {1, 1}};
        if (STATE.viewport.hasSource && STATE.bufferSize.x > 0 && STATE.bufferSize.y > 0) {
          const Vector2D BUFFER = STATE.bufferSize / STATE.scale;
          data.primarySurfaceUVTopLeft = STATE.viewport.source.pos() / BUFFER;
          data.primarySurfaceUVBottomRight = (STATE.viewport.source.pos() + STATE.viewport.source.size()) / BUFFER;
        }
        const auto BOX = CBox{POS + (offset - client.pos()) * STRETCH, STATE.size * STRETCH}.scale(pMonitor->m_scale).round();
        g_pHyprOpenGL->renderTexture(ctx, STATE.texture, BOX, data);
      },
      nullptr);
}

void COmarchyFloatingHyprBar::renderPass(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float &a, const float &fadeA) {
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW || !pMonitor)
    return;

  const auto BARCOLOR = g_pOmarchyFloatingGlobalState->config.barColor->value();
  const auto HEIGHT = g_pOmarchyFloatingGlobalState->config.barHeight->value();
  const auto PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();
  const auto ENABLETITLE = g_pOmarchyFloatingGlobalState->config.barTitleEnabled->value();
  const auto INACTIVECOLOR = g_pOmarchyFloatingGlobalState->config.inactiveButtonColor->value();

  if (INACTIVECOLOR > 0) {
    bool currentWindowFocus = PWINDOW == Desktop::focusState()->window();
    m_bWindowHasFocus = currentWindowFocus;
  }

  const bool FOCUSED = PWINDOW == Desktop::focusState()->window();

  const auto IMAGE = barImage(FOCUSED, static_cast<int>(std::round(assignedBoxGlobal().h * pMonitor->m_scale)));

  const auto INACTIVEBAR = g_pOmarchyFloatingGlobalState->config.inactiveBarColor->value();
  const auto baseColor = !FOCUSED && INACTIVEBAR != 0 ? INACTIVEBAR : BARCOLOR;
  const auto       APPCOLOR   = appColor();
  const CHyprColor DEST_COLOR = m_bForcedBarColor.value_or(APPCOLOR.value_or(configColor(baseColor)));
  // The app's color is taken as the app shows it, with no fade of the bar's
  // own trailing behind.
  if (APPCOLOR && DEST_COLOR == *APPCOLOR && DEST_COLOR != m_cRealBarColor->value())
    m_cRealBarColor->setValueAndWarp(DEST_COLOR);
  else if (DEST_COLOR != m_cRealBarColor->goal())
    *m_cRealBarColor = DEST_COLOR;

  // The theme's title color stays wherever it reads on the app's color, and
  // gives way to near black or near white where it doesn't.
  // A see-through bar shows what is behind it, which could be anything, so a
  // color is judged by the contrast it keeps over the darkest and the lightest
  // backdrop, and the theme's gives way only to one that reads better.
  std::optional<CHyprColor> contrastText;
  if (APPCOLOR && !m_bForcedTitleColor) {
    const double OPACITY = fadeA > 0.F ? std::clamp(a / fadeA, 0.F, 1.F) : 1.0;
    const double ALPHA   = std::clamp(APPCOLOR->a * OPACITY, 0.0, 1.0);
    const auto   OVER    = [&](double backdrop) {
      const auto MIX = [&](double v) { return v * ALPHA + backdrop * (1.0 - ALPHA); };
      return CHyprColor(MIX(APPCOLOR->r), MIX(APPCOLOR->g), MIX(APPCOLOR->b), 1.0);
    };
    const CHyprColor ON_BLACK = OVER(0.0), ON_WHITE = OVER(1.0);
    const auto       WORST    = [&](const CHyprColor &text) { return std::min(contrastRatio(text, ON_BLACK), contrastRatio(text, ON_WHITE)); };

    const double THEME = WORST(configTitleColor(FOCUSED));
    if (THEME < 3.0) {
      const CHyprColor DARK{0.12, 0.12, 0.12, 1.0}, LIGHT{0.94, 0.94, 0.94, 1.0};
      const auto       BEST = WORST(DARK) >= WORST(LIGHT) ? DARK : LIGHT;
      if (WORST(BEST) > THEME)
        contrastText = BEST;
    }
  }
  if (contrastText != m_contrastTextColor) {
    m_contrastTextColor = contrastText;
    m_contrastIconTex.clear();
    m_bTitleColorChanged = true;
  }

  CHyprColor color = m_cRealBarColor->value();

  color.a *= a;
  const bool SHOULDBLUR = !ctx.m_renderingSnapshot && shouldBlur(color);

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
  // A bar in the app's color is part of the window's look, so what is behind
  // it is blurred as Hyprland blurs what is behind the window: the blur's
  // radius scales with the window's opacity, and the blurred background is
  // laid down at the window's fade alone (or with its opacity too, when
  // decoration:blur:ignore_opacity is off).
  static auto PIGNOREOPACITY = CConfigValue<Config::BOOL>("decoration:blur:ignore_opacity");
  const bool LIKEWINDOW = SHOULDBLUR && blursLikeWindow();
  const float blurA = LIKEWINDOW && *PIGNOREOPACITY ? fadeA : a;
  CRegion blurDamage;
  SP<Render::ITexture> blurredBG;
  if (SHOULDBLUR && (ROUNDING || LIKEWINDOW) && !ctx.m_data.damage.empty()) {
    blurDamage = ctx.m_data.damage;
    blurDamage.intersect(blurBox);
    if (!blurDamage.empty()) {
      std::optional<Render::SBlurShape> shape;
      if (std::abs(blurBox.rot) < 0.0001F)
        shape = Render::SBlurShape{
            .box           = blurBox,
            .radius        = std::clamp(static_cast<float>(scaledRounding), 0.F, std::max(0.F, static_cast<float>(std::min(blurBox.w, blurBox.h)) * 0.5F)),
            .roundingPower = PWINDOW->presentation().roundingPower(),
        };
      if (LIKEWINDOW && g_pHyprRenderer->shouldUseNewBlurOptimizations(ctx, nullptr, PWINDOW))
        blurredBG = g_pHyprRenderer->getBlurTexture(ctx);
      if (!blurredBG) {
        if (const auto blurredFB = g_pHyprRenderer->blurMainFramebuffer(ctx, a, blurDamage, {.patternBox = blurBox, .owner = LIKEWINDOW ? PWINDOW : nullptr, .shape = shape}))
          blurredBG = blurredFB->getTexture();
      }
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

  const int  ROUND = static_cast<int>(scaledRounding);
  const auto POWER = PWINDOW->presentation().roundingPower();

  if (blurredBG && blurredBG->m_size.x > 0 && blurredBG->m_size.y > 0) {
    const auto savedRenderModif = ctx.m_data.renderModif;
    ctx.m_data.renderModif = {};
    const Vector2D uvTL = blurBox.pos() / blurredBG->m_size;
    const Vector2D uvBR = (blurBox.pos() + blurBox.size()) / blurredBG->m_size;
    g_pHyprOpenGL->renderTexture(ctx, blurredBG, blurBox,
                                 {
                                     .damage                      = &blurDamage,
                                     .a                           = blurA,
                                     .round                       = ROUND,
                                     .roundingPower               = POWER,
                                     .allowCustomUV               = true,
                                     .allowDim                    = false,
                                     .noAA                        = false,
                                     .primarySurfaceUVTopLeft     = uvTL,
                                     .primarySurfaceUVBottomRight = uvBR,
                                 });
    ctx.m_data.renderModif = savedRenderModif;
  }

  // A border between the bar and the window curves with the window, and has the
  // bar behind its corners. Without one the bar ends where the window starts.
  const bool SQUARE = ROUNDING && (PRECEDENCE || PWINDOW->presentation().borderSize() == 0) && PWINDOW->resource() && PWINDOW->resource()->m_current.texture;
  const CRegion DAMAGE = ctx.m_data.damage;
  if (SQUARE) {
    CBox content = CBox{PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) + PWINDOW->presentation().floatingOffset() + WORKSPACEOFFSET - pMonitor->m_position,
                        PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT)}
                       .scale(pMonitor->m_scale)
                       .round();
    ctx.m_data.renderModif.applyToBox(content);
    ctx.m_data.damage.subtract(content);
  }

  // Under an image nothing shows through, the color would only make the bar of
  // a see-through window more solid than the window. The rect still blurs.
  if (IMAGE && IMAGE->m_opaque)
    color.a = 0;

  // Settled on the app's color, that color is the window's own pixel, drawn
  // through the same texture path the window is, so the two come out of the
  // GPU the same to the last bit; a rectangle in that color rounds a little
  // differently.
  const bool SETTLED = APPCOLOR && DEST_COLOR == *APPCOLOR && !m_cRealBarColor->isBeingAnimated() && (LIKEWINDOW || !SHOULDBLUR);
  if (SETTLED && (!m_appPixelTex || m_appPixelTex->m_texID == 0)) {
    auto rgba     = m_appPixel->rgba;
    m_appPixelTex = g_pHyprRenderer->createTexture(DRM_FORMAT_ABGR8888, rgba.data(), 4, Vector2D{1, 1}, false, m_appPixel->opaque);
  }

  if (SETTLED && m_appPixelTex)
    g_pHyprOpenGL->renderTexture(ctx, m_appPixelTex, titleBarBox, {.a = a, .round = ROUND, .roundingPower = POWER});
  else
    g_pHyprOpenGL->renderRect(ctx, titleBarBox, color, {.round = ROUND, .roundingPower = POWER, .blur = SHOULDBLUR && !ROUNDING && !LIKEWINDOW, .blurA = a});

  // The rect above runs on below the bar, behind the window's rounded corners,
  // and the image's last row runs on with it.
  if (IMAGE)
    g_pHyprOpenGL->renderTexture(ctx, IMAGE, titleBarBox,
                                 {
                                     .a                           = a,
                                     .round                       = ROUND,
                                     .roundingPower               = POWER,
                                     .allowCustomUV               = true,
                                     .primarySurfaceUVTopLeft     = Vector2D(0, 0),
                                     .primarySurfaceUVBottomRight = Vector2D(1.0, titleBarBox.h / std::max(1.0, BARBUF.y)),
                                 });

  if (SQUARE) {
    ctx.m_data.damage = DAMAGE;
    squareTopCorners(ctx, pMonitor, a, ROUNDING);
  }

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

  if (ENABLETITLE) {
    // The app's name is steadier than a window title, which for a web app is often
    // just its domain or the page it is on. Windows no launcher claims keep theirs.
    std::string title = omarchyAppName(PWINDOW->metadata().appID());
    if (title.empty())
      title = PWINDOW->metadata().title();
    if (FOCUSED != m_bTitleFocused) {
      m_bTitleFocused = FOCUSED;
      m_bTitleColorChanged |= !m_bForcedTitleColor && configColor(g_pOmarchyFloatingGlobalState->config.inactiveTextColor->value()).a > 0;
    }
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
  const bool SHOWTITLE = ENABLETITLE && m_pTextTex;
  if (SHOWTITLE || ICONTEX) {
    const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
    const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();
    const auto LAYOUT = buttonLayout();

    const auto scaledBorderSize = PWINDOW->presentation().borderSize() * pMonitor->m_scale;
    const auto scaledButtonsSize = LAYOUT.titleRoom(ALIGN == "left") * pMonitor->m_scale;
    const auto scaledBarPadding = BARPADDING * pMonitor->m_scale;
    const auto scaledIconSize = ICONTEX ? std::round(iconSize() * pMonitor->m_scale) : 0.0;
    const auto scaledIconSpace = ICONTEX ? std::round(iconSpace() * pMonitor->m_scale) : 0.0;
    // The icon and the title are placed as one: left with the icon first, or
    // centered together. With the title off, the icon sits on its own.
    const auto groupWidth = SHOWTITLE ? (m_pTextTex->m_size.x + scaledIconSpace) : scaledIconSize;
    const auto groupOffset = ALIGN == "left" ? std::round(scaledBarPadding + LAYOUT.leftRoom * pMonitor->m_scale)
                                             : std::round((BARBUF.x - scaledBorderSize) / 2.0 - groupWidth / 2.0);

    // A plate for the title to read against, over a patterned bar image.
    auto plate = configColor(g_pOmarchyFloatingGlobalState->config.barTextPlate->value());
    if (SHOWTITLE && plate.a > 0) {
      const auto PADDING = std::round(g_pOmarchyFloatingGlobalState->config.barTextPlatePadding->value() * pMonitor->m_scale);
      CBox plateBox = {textBox.x + groupOffset - PADDING, textBox.y + std::round((BARBUF.y - m_pTextTex->m_size.y) / 2.0), groupWidth + PADDING * 2,
                       m_pTextTex->m_size.y};
      plateBox = plateBox.intersection(textBox);
      plate.a *= a;
      if (plateBox.w >= 1 && plateBox.h >= 1)
        g_pHyprOpenGL->renderRect(ctx, plateBox, plate, {});
    }

    if (ICONTEX) {
      const auto availableWidth = BARBUF.x - scaledBarPadding * 2 - scaledButtonsSize;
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

CRegion COmarchyFloatingHyprBar::shadowCutout(Render::CRenderContext &ctx, const Render::SWindowRenderPresentation &presentation) {
  const auto PWINDOW  = m_pWindow.lock();
  const auto PMONITOR = ctx.m_data.pMonitor.lock();
  if (!PWINDOW || !PMONITOR || !appColor() || m_hidden || !g_pOmarchyFloatingGlobalState->config.enabled->value() ||
      g_pOmarchyFloatingGlobalState->config.barHeight->value() < 1 || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
    return {};

  CBox box = assignedBoxGlobal();
  if (box.w < 1 || box.h < 1)
    return {};
  box.translate(-PMONITOR->m_position + presentation.floatingOffset).scale(PMONITOR->m_scale).round();
  ctx.m_data.renderModif.applyToBox(box);
  if (box.w < 1 || box.h < 1 || std::abs(box.rot) >= 0.0001F)
    return {};

  // The bar's top corners are rounded as the bar is drawn (renderPass), and
  // the shadow still shows past them, so the cut follows that curve row by
  // row: |dx|^p + |dy|^p <= R^p, p being the window's rounding power.
  const bool   PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();
  const auto   ROUNDING   = PWINDOW->presentation().rounding() + (PRECEDENCE ? 0 : PWINDOW->presentation().borderSize());
  const double SCALED     = ROUNDING > 0 ? std::max(0.0, static_cast<double>(ROUNDING * PMONITOR->m_scale - 2)) : 0.0;
  const double R          = std::min({std::floor(SCALED), std::floor(box.w / 2.0), std::floor(box.h)});
  const double POWER      = std::max(1.0, static_cast<double>(PWINDOW->presentation().roundingPower()));
  CRegion      cut{CBox{box.x, box.y + R, box.w, box.h - R}};
  for (int row = 0; row < static_cast<int>(R); ++row) {
    // Inset of the curve at the middle of this row, rounded out so the cut
    // never reaches past the bar's edge.
    const double DY    = R - row - 0.5;
    const double DX    = std::pow(std::max(0.0, std::pow(R, POWER) - std::pow(DY, POWER)), 1.0 / POWER);
    const double INSET = std::ceil(R - DX);
    if (box.w - 2 * INSET > 0)
      cut.add(CBox{box.x + INSET, box.y + row, box.w - 2 * INSET, 1});
  }
  return cut;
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
  m_contrastIconTex.clear();
  m_appColorStale = true;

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
  if (!workspaceTag.empty())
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
  if (m_hidden || !g_pOmarchyFloatingGlobalState->config.enabled->value()) {
    if (m_iButtonHoverState != 0) {
      m_iButtonHoverState = 0;
      damageEntire();
    }
    return;
  }

  const int HIT = buttonAt(buttonLayout(), cursorRelativeToBar());
  // Every bar hears every pointer move, and finding the window under the pointer
  // walks them all, so only a bar with a button there asks.
  const unsigned int hoverState = HIT >= 0 && HIT < 32 && inputIsValid() ? 1u << HIT : 0;

  if (hoverState != m_iButtonHoverState) {
    m_iButtonHoverState = hoverState;
    damageEntire();
  }
}
