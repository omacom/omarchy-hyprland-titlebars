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
#include "buttonGlyph.hpp"
#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <climits>

using namespace Render::GL;

static CHyprColor configColor(Config::INTEGER color) { return CHyprColor{static_cast<uint64_t>(color)}; }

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

  const auto PMONITOR = pWindow->m_monitor.lock();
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
  clearTopEdgeCursor();
  std::erase(g_pOmarchyFloatingGlobalState->bars, m_self);
}

long COmarchyFloatingHyprBar::barPixels(double scale) {
  return omarchyBarPixels(g_pOmarchyFloatingGlobalState->config.barHeight->value(), scale);
}

SDecorationPositioningInfo COmarchyFloatingHyprBar::getPositioningInfo() {
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();
  const auto PRECEDENCE = g_pOmarchyFloatingGlobalState->config.barPrecedenceOverBorder->value();

  SDecorationPositioningInfo info;
  info.policy = m_hidden ? DECORATION_POSITION_ABSOLUTE : DECORATION_POSITION_STICKY;
  info.edges = DECORATION_EDGE_TOP;
  info.priority = PRECEDENCE ? 10005 : 5000;
  info.reserved = true;
  // The bar is a whole number of device pixels tall on the window's monitor:
  // 30 at 1.25 is 37.5, which lands as 37 or 38 rows with where the window
  // sits, so nothing could stay centered in it. Reserving 38 / 1.25 = 30.4
  // keeps it 38 rows wherever the window is.
  const auto   MONITOR = m_pWindow ? m_pWindow->m_monitor.lock() : nullptr;
  const double SCALE   = MONITOR ? MONITOR->m_scale : 1.0;
  const double LOGICAL = barPixels(SCALE) / SCALE;
  info.desiredExtents = {Vector2D{0.0, m_hidden || !ENABLED ? 0.0 : LOGICAL}, Vector2D{0.0, 0.0}};
  return info;
}

void COmarchyFloatingHyprBar::onPositioningReply(const SDecorationPositioningReply &reply) {
  if (reply.assignedGeometry.size() != m_bAssignedBox.size())
    m_bWindowSizeChanged = true;

  m_bAssignedBox = reply.assignedGeometry;
}

std::string COmarchyFloatingHyprBar::getDisplayName() { return "Hyprbar"; }

bool COmarchyFloatingHyprBar::inputIsValid() {
  if (m_hidden || !g_pOmarchyFloatingGlobalState->config.enabled->value())
    return false;

  if (g_pSeatManager->m_seatGrab && !g_pSeatManager->m_seatGrab->accepts(m_pWindow->wlSurface()->resource()))
    return false;

  const auto MOUSE = g_pInputManager->getMouseCoordsInternal();
  auto PMONITOR = Desktop::focusState()->monitor();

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
  auto &owner = g_pOmarchyFloatingGlobalState->topEdgeCursorOwner;
  if (owner != this)
    return;

  owner = nullptr;
  m_topEdgeShape.clear();
  Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
}

bool COmarchyFloatingHyprBar::startTopEdgeResize(Event::SCallbackInfo &info, PHLWINDOW window, const Vector2D &coords) {
  if (topEdgeShapeAt(window, coords).empty())
    return false;

  if (Desktop::focusState()->window() != window)
    Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
  Desktop::windowState()->raise(window);

  g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_RESIZE);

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
}

void COmarchyFloatingHyprBar::handleMovement() {
  const auto window = m_pWindow.lock();
  const auto cursor = g_pInputManager->getMouseCoordsInternal();
  const auto bar = assignedBoxGlobal();
  const auto anchor = std::clamp((cursor.x - bar.x) / std::max(1.0, bar.w), 0.0, 1.0);
  const auto offset = std::clamp(cursor.y - bar.y, 0.0, bar.h);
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

bool COmarchyFloatingHyprBar::doButtonPress(const Vector2D &coords) {
  const int BUTTON = buttonAt(coords);
  if (BUTTON < 0)
    return false;

  Config::Supplementary::executor()->spawn(windowCommand(g_pOmarchyFloatingGlobalState->buttons[BUTTON].cmd, m_pWindow.lock()));
  return true;
}

void COmarchyFloatingHyprBar::renderBarTitle(const Vector2D &bufferSize, const float scale) {
  const auto COLORVAL = g_pOmarchyFloatingGlobalState->config.textColor->value();
  const auto SIZE = g_pOmarchyFloatingGlobalState->config.barTextSize->value();
  const auto WEIGHT = g_pOmarchyFloatingGlobalState->config.barTextWeight->value();
  const auto FONT = g_pOmarchyFloatingGlobalState->config.barTextFont->value();
  const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();
  const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();

  const int scaledSize = std::round(SIZE * scale);
  const auto scaledButtonsSpan = buttonsSpan(bufferSize.x, barPixels(scale), scale);
  const auto scaledBarPadding = BARPADDING * scale;
  const int paddingTotal = scaledBarPadding * 2 + scaledButtonsSpan + (ALIGN != "left" ? scaledButtonsSpan : 0) + (iconTexture(scale) ? std::round(iconSpace() * scale) : 0);
  const int maxWidth = std::clamp(static_cast<int>(bufferSize.x - paddingTotal), 0, INT_MAX);

  if (m_szLastTitle.empty() || maxWidth < 1) {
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
  Hyprgraphics::CImage image(m_szIcon, Vector2D{PX, PX});
  if (!image.success() || !image.cairoSurface())
    return slot->second;

  const auto SOURCE = image.cairoSurface()->cairo();
  const int  WIDTH  = cairo_image_surface_get_width(SOURCE);
  const int  HEIGHT = cairo_image_surface_get_height(SOURCE);
  if ((WIDTH == PX && HEIGHT == PX) || WIDTH <= 0 || HEIGHT <= 0) {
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

// The buttons that fit, as boxes in device pixels from the bar's top left
// corner, for a bar barW by barH device pixels. Drawing, hover and clicks all
// lay the buttons out here, so what is pressed is what is drawn. Every length
// is whole pixels: the edge padding and the gaps are each one width, and a
// button sits in the middle of the bar's height, with its width of the same
// parity as its sign's stroke, so the sign sits in the middle of the button.
std::vector<CBox> COmarchyFloatingHyprBar::buttonBoxes(double barW, double barH, double scale) {
  const bool RIGHT = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value() != "left";
  const long WIDTH = std::lround(barW), HEIGHT = std::lround(barH);

  // A button keeps the same room on every side: the space above and below it
  // in the bar is also the space to the bar's end and to the next button, so
  // the end button sits as far from the side as from the top.
  std::vector<CBox> boxes;
  long              edge = -1;
  for (const auto &button : g_pOmarchyFloatingGlobalState->buttons) {
    const long PX     = std::min(HEIGHT, static_cast<long>(omarchyButtonPixels(button.size, scale)));
    const long MARGIN = std::max(0L, (HEIGHT - PX) / 2);
    if (edge < 0)
      edge = MARGIN;
    if (edge + PX + MARGIN > WIDTH)
      break;
    boxes.emplace_back(static_cast<double>(RIGHT ? WIDTH - edge - PX : edge), static_cast<double>(MARGIN), PX, PX);
    edge += PX + MARGIN;
  }
  return boxes;
}

// How far the buttons reach into the bar from their end, in device pixels:
// the margin before the first and every button with the gap after it, so a
// title kept bar_padding clear of this is kept clear of the buttons.
double COmarchyFloatingHyprBar::buttonsSpan(double barW, double barH, double scale) {
  const auto BOXES = buttonBoxes(barW, barH, scale);
  if (BOXES.empty())
    return 0;
  const auto &LAST = BOXES.back();
  const bool  RIGHT = g_pOmarchyFloatingGlobalState->config.barButtonsAlignment->value() != "left";
  return RIGHT ? std::lround(barW) - LAST.x + LAST.y : LAST.x + LAST.w + LAST.y;
}

int COmarchyFloatingHyprBar::buttonAt(const Vector2D &coords) {
  const auto WINDOW = m_pWindow.lock();
  if (!WINDOW)
    return -1;
  const auto   MONITOR = WINDOW->m_monitor.lock();
  const double SCALE   = MONITOR ? MONITOR->m_scale : 1.0;
  const auto   BAR     = assignedBoxGlobal();
  const auto   BOXES   = buttonBoxes(BAR.w * SCALE, barPixels(SCALE), SCALE);
  const auto   POINT   = coords * SCALE;

  for (size_t i = 0; i < BOXES.size(); ++i) {
    // The gap around a button is its margin, so half of it is the button's.
    const auto HIT = BOXES[i].copy().expand(BOXES[i].y / 2.0);
    if (POINT.x >= HIT.x && POINT.x < HIT.x + HIT.w && POINT.y >= HIT.y && POINT.y < HIT.y + HIT.h)
      return static_cast<int>(i);
  }
  return -1;
}

void COmarchyFloatingHyprBar::renderBarButtons(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto INACTIVECOLOR = g_pOmarchyFloatingGlobalState->config.inactiveButtonColor->value();
  const auto BUTTONROUNDING = g_pOmarchyFloatingGlobalState->config.buttonRounding->value();
  const auto BUTTONBORDERSIZE = g_pOmarchyFloatingGlobalState->config.buttonBorderSize->value();
  const auto BUTTONBORDERCOLOR = g_pOmarchyFloatingGlobalState->config.buttonBorderColor->value();

  const auto BOXES = buttonBoxes(barBox->w, barBox->h, scale);
  const auto OWNER = m_pWindow.lock();
  const bool ROUNDHOVER = OWNER && OWNER->presentation().rounding() > 0;
  const bool INVALIDATEICONS = m_bButtonsDirty || m_bWindowSizeChanged;

  // The window can move under a still pointer, so hover is settled here too.
  const int HOVERED = buttonAt(cursorRelativeToBar());
  m_iButtonHoverState = HOVERED >= 0 ? 1u << HOVERED : 0;

  for (size_t i = 0; i < BOXES.size(); ++i) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const CBox buttonBox = BOXES[i].copy().translate(barBox->pos());

    auto color = button.bgcol;

    if (INACTIVECOLOR > 0) {
      color = m_bWindowHasFocus ? color : configColor(INACTIVECOLOR);
      if (INVALIDATEICONS && button.userfg)
        button.iconTex.clear();
    }

    color.a *= a;

    const int maxRounding = static_cast<int>(buttonBox.w / 2);
    const int rounding = BUTTONROUNDING < 0 ? maxRounding : std::clamp(static_cast<int>(std::round(BUTTONROUNDING * scale)), 0, maxRounding);
    const int borderSize = std::clamp(static_cast<int>(std::round(BUTTONBORDERSIZE * scale)), 0, maxRounding);

    if (borderSize > 0) {
      auto borderColor = configColor(BUTTONBORDERCOLOR);
      borderColor.a *= a;
      g_pHyprOpenGL->renderRect(ctx, buttonBox, borderColor, {.round = rounding});
      auto face = buttonBox.copy().expand(-borderSize);
      g_pHyprOpenGL->renderRect(ctx, face, color, {.round = std::max(0, rounding - borderSize)});
    } else
      g_pHyprOpenGL->renderRect(ctx, buttonBox, color, {.round = rounding});

    // A hovered button lifts its face in its own icon color, which follows any theme.
    if (static_cast<int>(i) == HOVERED) {
      auto hover = button.userfg ? button.fgcol : (button.bgcol.r + button.bgcol.g + button.bgcol.b < 1) ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);
      hover.a = 0.18 * a;
      // A circle when the system rounds window corners, a square when it
      // doesn't, so the hover matches the windows around it.
      g_pHyprOpenGL->renderRect(ctx, buttonBox, hover, {.round = ROUNDHOVER ? maxRounding : 0, .roundingPower = 2.F});
    }
  }
}

void COmarchyFloatingHyprBar::renderBarButtonsText(Render::CRenderContext &ctx, CBox *barBox, const float scale, const float a) {
  const auto ICONONHOVER = g_pOmarchyFloatingGlobalState->config.iconOnHover->value();
  const auto BOXES = buttonBoxes(barBox->w, barBox->h, scale);

  for (size_t i = 0; i < BOXES.size(); ++i) {
    auto &button = g_pOmarchyFloatingGlobalState->buttons[i];
    const CBox buttonBox = BOXES[i].copy().translate(barBox->pos());

    auto &iconTex = button.iconTex[static_cast<int>(std::round(scale * 100))];
    if ((!iconTex || iconTex->m_texID == 0) && !button.icon.empty()) {
      auto fgcol = button.userfg ? button.fgcol : (button.bgcol.r + button.bgcol.g + button.bgcol.b < 1) ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);

      // Close, maximize and minimize are drawn to fill the button exactly;
      // any other icon is text.
      if (const auto GLYPH = omarchyButtonGlyph(button.icon, fgcol.r, fgcol.g, fgcol.b, fgcol.a, static_cast<int>(buttonBox.w), omarchyButtonStroke(scale))) {
        iconTex = g_pHyprRenderer->createTexture(GLYPH);
        cairo_surface_destroy(GLYPH);
      } else
        iconTex = g_pHyprRenderer->renderText(button.icon, fgcol, std::round(button.size * 0.62 * scale), false, "sans", buttonBox.w);
    }

    if (!iconTex || iconTex->m_texID == 0 || (ICONONHOVER && m_iButtonHoverState == 0))
      continue;

    CBox pos = buttonBox;
    if (iconTex->m_size != buttonBox.size()) {
      pos = {buttonBox.x + std::floor((buttonBox.w - iconTex->m_size.x) / 2.0), buttonBox.y + std::floor((buttonBox.h - iconTex->m_size.y) / 2.0), iconTex->m_size.x,
             iconTex->m_size.y};
    }
    g_pHyprOpenGL->renderTexture(ctx, iconTex, pos, {.a = a});
  }
}

void COmarchyFloatingHyprBar::draw(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float &a, const Render::SWindowRenderPresentation &presentation) {
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();

  if (m_bLastEnabledState != ENABLED) {
    m_bLastEnabledState = ENABLED;
    g_pDecorationPositioner->repositionDeco(this);
  }

  // The bar's height is whole device pixels on the window's monitor, so a
  // window moved to a monitor of another scale needs it measured again.
  if (const auto MONITOR = validMapped(m_pWindow) ? m_pWindow->m_monitor.lock() : nullptr; MONITOR && MONITOR->m_scale != m_fReservedScale) {
    m_fReservedScale = MONITOR->m_scale;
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

  if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
    return;

  auto data = COmarchyFloatingBarPassElement::SBarData{this, a};
  Render::IHyprRenderer::addPassElement(ctx, makeUnique<COmarchyFloatingBarPassElement>(data));
}

void COmarchyFloatingHyprBar::renderPass(Render::CRenderContext &ctx, PHLMONITOR pMonitor, const float &a) {
  const auto PWINDOW = m_pWindow.lock();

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
    if (currentWindowFocus != m_bWindowHasFocus) {
      m_bWindowHasFocus = currentWindowFocus;
      m_bButtonsDirty = true;
    }
  }

  const auto INACTIVEBAR = g_pOmarchyFloatingGlobalState->config.inactiveBarColor->value();
  const auto baseColor = PWINDOW != Desktop::focusState()->window() && INACTIVEBAR != 0 ? INACTIVEBAR : BARCOLOR;
  const CHyprColor DEST_COLOR = m_bForcedBarColor.value_or(configColor(baseColor));
  if (DEST_COLOR != m_cRealBarColor->goal())
    *m_cRealBarColor = DEST_COLOR;

  CHyprColor color = m_cRealBarColor->value();

  color.a *= a;
  const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";
  const bool SHOULDBLUR = ENABLEBLUR && *PENABLEBLURGLOBAL && color.a < 1.F;

  if (HEIGHT < 1) {
    m_iLastHeight = HEIGHT;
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

  g_pHyprOpenGL->scissor(ctx, titleBarBox);

  if (ROUNDING) {
    // the +1 is a shit garbage temp fix until renderRect supports an alpha matte
    CBox windowBox = {PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x + PWINDOW->presentation().floatingOffset().x - pMonitor->m_position.x + 1,
                      PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y + PWINDOW->presentation().floatingOffset().y - pMonitor->m_position.y + 1,
                      PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x - 2, PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y - 2};

    if (windowBox.w < 1 || windowBox.h < 1)
      return;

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
    g_pHyprOpenGL->renderRect(ctx, windowBox, CHyprColor(0, 0, 0, 0), {.round = scaledRounding, .roundingPower = m_pWindow->presentation().roundingPower()});
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glStencilFunc(GL_NOTEQUAL, 1, -1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
  }

  g_pHyprOpenGL->renderRect(ctx, titleBarBox, color, {.round = static_cast<int>(scaledRounding), .roundingPower = PWINDOW->presentation().roundingPower(), .blur = SHOULDBLUR, .blurA = a});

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

  // The bar as it lands on the pixel grid, from its rounded top edge to the
  // rounded top of the window below it, which is what everything in it is
  // centered in.
  const double BARBOTTOM = std::round((DECOBOX.y + DECOBOX.h - pMonitor->m_position.y + PWINDOW->presentation().floatingOffset().y) * pMonitor->m_scale);
  CBox         textBox   = {titleBarBox.x, titleBarBox.y, titleBarBox.w, std::max(1.0, BARBOTTOM - titleBarBox.y)};
  const bool SHOWTITLE = ENABLETITLE && m_pTextTex;
  if (SHOWTITLE || ICONTEX) {
    const auto BARPADDING = g_pOmarchyFloatingGlobalState->config.barPadding->value();
    const auto ALIGN = g_pOmarchyFloatingGlobalState->config.barTextAlign->value();

    const auto scaledBorderSize = PWINDOW->presentation().borderSize() * pMonitor->m_scale;
    const auto scaledButtonsSpan = buttonsSpan(textBox.w, textBox.h, pMonitor->m_scale);
    const auto scaledBarPadding = BARPADDING * pMonitor->m_scale;
    const auto scaledIconSize = ICONTEX ? std::round(iconSize() * pMonitor->m_scale) : 0.0;
    const auto scaledIconSpace = ICONTEX ? std::round(iconSpace() * pMonitor->m_scale) : 0.0;
    // The icon and the title are placed as one: left with the icon first, or
    // centered together. With the title off, the icon sits on its own.
    const auto groupWidth = SHOWTITLE ? (m_pTextTex->m_size.x + scaledIconSpace) : scaledIconSize;
    const auto groupOffset = ALIGN == "left" ? std::round(scaledBarPadding + (BUTTONSRIGHT ? 0 : scaledButtonsSpan))
                                             : std::round((BARBUF.x - scaledBorderSize) / 2.0 - groupWidth / 2.0);

    if (ICONTEX) {
      const auto availableWidth = BARBUF.x - scaledBarPadding * 2 - scaledButtonsSpan - (ALIGN != "left" ? scaledButtonsSpan : 0);
      if (availableWidth >= scaledIconSize) {
        CBox iconBox = {textBox.x + groupOffset, textBox.y + std::floor((textBox.h - scaledIconSize) / 2.0), scaledIconSize, scaledIconSize};
        g_pHyprOpenGL->renderTexture(ctx, ICONTEX, iconBox, {.a = a});
      }
    }

    if (SHOWTITLE) {
      const auto xOffset = groupOffset + scaledIconSpace;
      const auto yOffset = std::floor((textBox.h - m_pTextTex->m_size.y) / 2.0);
      CBox titleBox = {textBox.x + xOffset, textBox.y + yOffset, m_pTextTex->m_size.x, m_pTextTex->m_size.y};
      g_pHyprOpenGL->renderTexture(ctx, m_pTextTex, titleBox, {.a = a});
    }
  }

  renderBarButtons(ctx, &textBox, pMonitor->m_scale, a);
  m_bButtonsDirty = false;

  g_pHyprOpenGL->scissor(ctx, nullptr);

  renderBarButtonsText(ctx, &textBox, pMonitor->m_scale, a);

  m_bWindowSizeChanged = false;
  m_bTitleColorChanged = false;

  // dynamic updates change the extents
  if (m_iLastHeight != HEIGHT) {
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
  m_bButtonsDirty = true;
  m_bTitleColorChanged = true;
  m_pTextTex = nullptr;
  m_titleTexByScale.clear();
  m_iconTexByScale.clear();

  g_pDecorationPositioner->repositionDeco(this);

  // Bars start disabled, so the reload that enables them has to make room for
  // them, as a change in m_hidden does.
  const auto ENABLED = g_pOmarchyFloatingGlobalState->config.enabled->value();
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
    g_pDecorationPositioner->repositionDeco(this);
    if (const auto monitor = PWINDOW->m_monitor.lock())
      monitor->m_scheduledRecalc = true;
  }
  if (prevForcedTitleColor != m_bForcedTitleColor)
    m_bTitleColorChanged = true;
}

void COmarchyFloatingHyprBar::damageOnButtonHover() {
  const int HOVERED = buttonAt(cursorRelativeToBar());
  const unsigned int hoverState = HOVERED >= 0 ? 1u << HOVERED : 0;

  if (hoverState != m_iButtonHoverState) {
    m_iButtonHoverState = hoverState;
    damageEntire();
  }
}
