#include "frameDeco.hpp"

#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/helpers/MiscFunctions.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>
#include <hyprgraphics/image/Image.hpp>

#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>

#include "images.hpp"

using namespace Render::GL;

static constexpr uint32_t ALL_EDGES = DECORATION_EDGE_TOP | DECORATION_EDGE_BOTTOM | DECORATION_EDGE_LEFT | DECORATION_EDGE_RIGHT;

static constexpr int MAX_IMAGE_SIDE = 1024;

// The side of a square image in its own pixels, or 0. An SVG says it on its
// opening tag, and the image loader has to be told one.
static int readImageSide(const std::string &path) {
  if (!omarchyLoadable(path))
    return 0;
  if (!path.ends_with(".svg")) {
    Hyprgraphics::CImage image(path);
    return image.success() && image.cairoSurface() ? std::min(image.cairoSurface()->size().x, image.cairoSurface()->size().y) : 0;
  }
  std::ifstream file(path, std::ios::binary);
  std::string head(4096, '\0');
  file.read(head.data(), head.size());
  const auto TAG = head.find("<svg");
  const auto WIDTH = TAG == std::string::npos ? TAG : head.find(" width=\"", TAG);
  return WIDTH == std::string::npos ? 0 : std::atoi(head.c_str() + WIDTH + 8);
}

static int imageSide(const std::string &path) {
  const auto [slot, fresh] = g_pOmarchyFloatingGlobalState->frameImageSides.try_emplace(path);
  if (fresh)
    slot->second = readImageSide(path);
  return slot->second;
}

// The image for a window, or nothing when there is none to draw.
static std::string frameImage(const bool focused) {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  const auto SLICE = CONFIG.frameSlice->value();
  const auto usable = [&](const std::string &path) {
    const int SIDE = path.empty() ? 0 : imageSide(path);
    return SLICE > 0 && SIDE > SLICE * 2 && SIDE <= MAX_IMAGE_SIDE;
  };
  const std::string IMAGE = CONFIG.frameImage->value(), INACTIVE = CONFIG.frameImageInactive->value();
  if (!usable(IMAGE))
    return "";
  return !focused && usable(INACTIVE) ? INACTIVE : IMAGE;
}

COmarchyFloatingFrame::COmarchyFloatingFrame(PHLWINDOW window) : IHyprWindowDecoration(window), m_pWindow(window) {}

COmarchyFloatingFrame::~COmarchyFloatingFrame() {
  if (g_pOmarchyFloatingGlobalState)
    std::erase(g_pOmarchyFloatingGlobalState->frames, m_self);
}

int COmarchyFloatingFrame::size() {
  const auto &STATE = g_pOmarchyFloatingGlobalState;
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW || frameImage(true).empty())
    return 0;
  const auto &PROPS = PWINDOW->m_ruleApplicator->m_otherProps.props;
  if (PROPS.contains(STATE->noframeRuleIdx) && truthy(PROPS.at(STATE->noframeRuleIdx)->effect))
    return 0;
  return std::clamp<Config::INTEGER>(STATE->config.frameSize->value(), 0, 128);
}

SDecorationPositioningInfo COmarchyFloatingFrame::getPositioningInfo() {
  const double SIZE = m_iLastSize = size();
  SDecorationPositioningInfo info;
  info.policy = SIZE > 0 ? DECORATION_POSITION_STICKY : DECORATION_POSITION_ABSOLUTE;
  info.edges = ALL_EDGES;
  // Outside the border and the titlebar.
  info.priority = 1000;
  info.reserved = true;
  info.desiredExtents = {{SIZE, SIZE}, {SIZE, SIZE}};
  return info;
}

void COmarchyFloatingFrame::onPositioningReply(const SDecorationPositioningReply &reply) { m_bAssignedBox = reply.assignedGeometry; }

CBox COmarchyFloatingFrame::boxGlobal() {
  const auto PWINDOW = m_pWindow.lock();
  if (!validMapped(PWINDOW) || m_iLastSize < 1)
    return {};
  CBox box = m_bAssignedBox;
  box.translate(g_pDecorationPositioner->getEdgeDefinedPoint(ALL_EDGES, m_pWindow));
  if (const auto WORKSPACE = PWINDOW->m_workspace; WORKSPACE && !(PWINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED))
    box.translate(WORKSPACE->m_renderOffset->value());
  return box;
}

void COmarchyFloatingFrame::damageEntire() { g_pHyprRenderer->damageBox(boxGlobal()); }

void COmarchyFloatingFrame::updateWindow(PHLWINDOW) { damageEntire(); }

// After a reload or a change of rules, which can bring, resize or drop the frame.
void COmarchyFloatingFrame::refresh() {
  damageEntire();
  if (size() != m_iLastSize) {
    g_pDecorationPositioner->repositionDeco(this);
    if (const auto PWINDOW = m_pWindow.lock())
      if (const auto MONITOR = PWINDOW->m_monitor.lock())
        MONITOR->m_scheduledRecalc = true;
  }
  damageEntire();
}

void COmarchyFloatingFrame::draw(Render::CRenderContext &ctx, PHLMONITOR, const float &a, const Render::SWindowRenderPresentation &) {
  const auto PWINDOW = m_pWindow.lock();
  if (m_iLastSize < 1 || !validMapped(PWINDOW) || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
    return;
  Render::IHyprRenderer::addPassElement(ctx, makeUnique<COmarchyFloatingFramePassElement>(m_self, a));
}

// The outline of a rounded rectangle as Hyprland rounds one, where the power 2
// is a circle and more is squarer.
static void roundedPath(cairo_t *cr, const double x, const double y, const double w, const double h, const double radius, const double power) {
  static constexpr int STEPS = 48;
  const auto corner = [&](const double cx, const double cy, const double from) {
    for (int i = 0; i <= STEPS; ++i) {
      const double T = from + M_PI_2 * i / STEPS, C = std::cos(T), S = std::sin(T);
      cairo_line_to(cr, cx + std::copysign(std::pow(std::abs(C), 2 / power), C) * radius, cy + std::copysign(std::pow(std::abs(S), 2 / power), S) * radius);
    }
  };
  cairo_new_sub_path(cr);
  corner(x + w - radius, y + radius, -M_PI_2);
  corner(x + w - radius, y + h - radius, 0);
  corner(x + radius, y + h - radius, M_PI_2);
  corner(x + radius, y + radius, M_PI);
  cairo_close_path(cr);
}

// Lays the image out around the smallest window that has a straight stretch of
// every edge, and cuts that into the eight pieces drawn around any window. The corner
// pieces reach past the curve of the window's own corners, where they show the
// image's middle.
static SOmarchyFloatingFrameTextures buildFrame(const std::string &path, const int slice, const int px, const int rounding, const double power) {
  SOmarchyFloatingFrameTextures frame;

  const int TILE = std::max(1, int(std::round(double(imageSide(path) - slice * 2) * px / slice)));
  if (px < 1 || TILE > MAX_IMAGE_SIDE)
    return frame;
  const auto ART = omarchyLoadSurface(path, TILE + px * 2, TILE + px * 2, true);
  if (!ART)
    return frame;

  // A whole number of tiles between the corners, so both ends start on one.
  const int CORNER = px + rounding;
  // One of them clears the curve of both corners.
  const int CURVED = (rounding + TILE - 1) / TILE;
  const int TILES = CURVED * 2 + 1;
  const int SIDE = px * 2 + TILE * TILES;
  const auto WHOLE = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SIDE, SIDE);
  const auto CR = cairo_create(WHOLE);

  // Both arrays: the first corner, the repeated middle, the last corner.
  const int FROM[] = {0, px, px + TILE}, LENGTH[] = {px, TILE, px};
  const auto start = [&](const int i) { return i == 0 ? 0 : i <= TILES ? px + (i - 1) * TILE : SIDE - px; };
  const auto part = [&](const int i) { return i == 0 ? 0 : i <= TILES ? 1 : 2; };
  for (int row = 0; row <= TILES + 1; ++row)
    for (int column = 0; column <= TILES + 1; ++column) {
      const int X = start(column), Y = start(row), C = part(column), R = part(row);
      cairo_set_source_surface(CR, ART, X - FROM[C], Y - FROM[R]);
      cairo_pattern_set_filter(cairo_get_source(CR), CAIRO_FILTER_NEAREST);
      cairo_rectangle(CR, X, Y, LENGTH[C], LENGTH[R]);
      cairo_fill(CR);
    }

  // Rounded like the window outside, and open inside, a pixel under the window
  // so no light gets through along the curve.
  cairo_set_operator(CR, CAIRO_OPERATOR_DEST_IN);
  if (rounding > 0) {
    roundedPath(CR, 0, 0, SIDE, SIDE, CORNER, power);
    cairo_set_source_rgba(CR, 1, 1, 1, 1);
    cairo_fill(CR);
  }
  cairo_set_operator(CR, CAIRO_OPERATOR_CLEAR);
  const int UNDER = rounding > 0 ? 1 : 0;
  roundedPath(CR, px + UNDER, px + UNDER, SIDE - (px + UNDER) * 2, SIDE - (px + UNDER) * 2, std::max(0, rounding - UNDER), power);
  cairo_fill(CR);
  cairo_destroy(CR);
  cairo_surface_flush(WHOLE);
  cairo_surface_destroy(ART);

  const auto cut = [&](const int x, const int y, const int w, const int h) {
    const auto PIECE = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    const auto PCR = cairo_create(PIECE);
    cairo_set_source_surface(PCR, WHOLE, -x, -y);
    cairo_paint(PCR);
    cairo_destroy(PCR);
    cairo_surface_flush(PIECE);
    const auto TEXTURE = omarchyCreateTexture(PIECE);
    cairo_surface_destroy(PIECE);
    return TEXTURE;
  };
  const int MIDDLE = px + CURVED * TILE;
  const int FAR = SIDE - CORNER;
  frame.tile = TILE;
  frame.corners = {cut(0, 0, CORNER, CORNER), cut(FAR, 0, CORNER, CORNER), cut(0, FAR, CORNER, CORNER), cut(FAR, FAR, CORNER, CORNER)};
  frame.edges = {cut(MIDDLE, 0, TILE, px), cut(MIDDLE, SIDE - px, TILE, px), cut(0, MIDDLE, px, TILE), cut(SIDE - px, MIDDLE, px, TILE)};
  cairo_surface_destroy(WHOLE);
  return frame;
}

static const SOmarchyFloatingFrameTextures &frameTextures(const std::string &path, const int px, const int rounding, const double power) {
  const int SLICE = g_pOmarchyFloatingGlobalState->config.frameSlice->value();
  const auto [slot, fresh] = g_pOmarchyFloatingGlobalState->frameTextures.try_emplace(std::format("{}:{}:{}:{}:{}", SLICE, px, rounding, power, path));
  if (fresh || (slot->second.tile && slot->second.corners[0]->m_texID == 0))
    slot->second = buildFrame(path, SLICE, px, rounding, power);
  return slot->second;
}

void COmarchyFloatingFrame::renderPass(Render::CRenderContext &ctx, PHLMONITOR monitor, const float a) {
  const auto PWINDOW = m_pWindow.lock();
  const auto GLOBAL = boxGlobal();
  if (!PWINDOW || GLOBAL.w < 1 || GLOBAL.h < 1)
    return;

  CBox outer = GLOBAL;
  outer.translate(PWINDOW->presentation().floatingOffset() - monitor->m_position).scale(monitor->m_scale).round();

  const int PX = std::round(m_iLastSize * monitor->m_scale);
  const auto RADIUS = PWINDOW->presentation().rounding();
  const int ROUNDING = RADIUS > 0 ? std::round((RADIUS + PWINDOW->presentation().borderSize()) * monitor->m_scale) : 0;
  const int CORNER = PX + ROUNDING;
  if (outer.w < CORNER * 2 || outer.h < CORNER * 2)
    return;

  const auto IMAGE = frameImage(PWINDOW == Desktop::focusState()->window());
  if (IMAGE.empty())
    return;
  const auto &FRAME = frameTextures(IMAGE, PX, ROUNDING, PWINDOW->presentation().roundingPower());
  if (!FRAME.tile)
    return;

  const double RIGHT = outer.x + outer.w - CORNER, BOTTOM = outer.y + outer.h - CORNER;
  const Vector2D AT[] = {{outer.x, outer.y}, {RIGHT, outer.y}, {outer.x, BOTTOM}, {RIGHT, BOTTOM}};
  for (int i = 0; i < 4; ++i)
    g_pHyprOpenGL->renderTexture(ctx, FRAME.corners[i], CBox{AT[i], Vector2D(CORNER, CORNER)}, {.a = a});

  // A whole number of tiles fits between the corners, stretched a touch to do
  // so. A corner piece covers the start of the first and the end of the last.
  const auto edge = [&](const SP<Render::ITexture> &texture, const CBox &box, const bool across) {
    const double LENGTH = across ? box.w : box.h;
    if (LENGTH < 1)
      return;
    const double COVERED = double(ROUNDING) / FRAME.tile;
    const double TILES = std::max(std::ceil(COVERED * 2 + 0.01), std::round((LENGTH + ROUNDING * 2) / FRAME.tile));
    const double FROM = COVERED, TO = TILES - COVERED;
    g_pHyprOpenGL->renderTexture(ctx, texture, box,
                                 {
                                     .a = a,
                                     .allowCustomUV = true,
                                     .wrapX = across ? WRAP_REPEAT : WRAP_CLAMP_TO_EDGE,
                                     .wrapY = across ? WRAP_CLAMP_TO_EDGE : WRAP_REPEAT,
                                     .primarySurfaceUVTopLeft = across ? Vector2D(FROM, 0.0) : Vector2D(0.0, FROM),
                                     .primarySurfaceUVBottomRight = across ? Vector2D(TO, 1.0) : Vector2D(1.0, TO),
                                 });
  };
  const double W = outer.w - CORNER * 2, H = outer.h - CORNER * 2;
  edge(FRAME.edges[0], {outer.x + CORNER, outer.y, W, double(PX)}, true);
  edge(FRAME.edges[1], {outer.x + CORNER, outer.y + outer.h - PX, W, double(PX)}, true);
  edge(FRAME.edges[2], {outer.x, outer.y + CORNER, double(PX), H}, false);
  edge(FRAME.edges[3], {outer.x + outer.w - PX, outer.y + CORNER, double(PX), H}, false);
}

std::vector<UP<IPassElement>> COmarchyFloatingFramePassElement::draw(Render::CRenderContext &ctx) {
  const auto DECO = m_deco.lock();
  const auto MONITOR = ctx.m_data.pMonitor.lock();
  if (DECO && MONITOR && g_pOmarchyFloatingGlobalState)
    DECO->renderPass(ctx, MONITOR, m_a);
  return {};
}

std::optional<CBox> COmarchyFloatingFramePassElement::boundingBox(Render::CRenderContext &ctx) {
  const auto DECO = m_deco.lock();
  const auto MONITOR = ctx.m_data.pMonitor.lock();
  if (!DECO || !MONITOR)
    return std::nullopt;
  CBox box = DECO->boxGlobal();
  if (const auto WINDOW = DECO->getOwner())
    box.translate(WINDOW->presentation().floatingOffset());
  return box.translate(-MONITOR->m_position).expand(2);
}
