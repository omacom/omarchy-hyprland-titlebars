#include "frameDeco.hpp"

#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/helpers/MiscFunctions.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include <algorithm>
#include <cmath>
#include <format>

#include "images.hpp"

using namespace Render::GL;

static constexpr uint32_t ALL_EDGES = DECORATION_EDGE_TOP | DECORATION_EDGE_BOTTOM | DECORATION_EDGE_LEFT | DECORATION_EDGE_RIGHT;

static constexpr int MAX_IMAGE_SIDE = 1024;
// The same side as drawn, in physical pixels.
static constexpr int MAX_DRAWN_SIDE = 4096;
static constexpr size_t MAX_CACHE_BYTES = 64 << 20;

static int frameSize() { return std::clamp<Config::INTEGER>(g_pOmarchyFloatingGlobalState->config.frameSize->value(), 0, 128); }

// The side the config says the image has: two corners and what repeats between
// them. 0 when that makes no frame.
static int imageSide() {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  const auto SLICE = CONFIG.frameSlice->value(), REPEAT = CONFIG.frameRepeat->value();
  if (SLICE < 1 || REPEAT < 1 || SLICE > MAX_IMAGE_SIDE || REPEAT > MAX_IMAGE_SIDE || SLICE * 2 + REPEAT > MAX_IMAGE_SIDE)
    return 0;
  const auto SIDE = SLICE * 2 + REPEAT;
  return frameSize() * SIDE / SLICE > MAX_IMAGE_SIDE ? 0 : SIDE;
}

static bool loads(const std::string &path) {
  if (path.empty())
    return false;
  const auto [slot, fresh] = g_pOmarchyFloatingGlobalState->frameImages.try_emplace(path);
  if (fresh)
    if (const auto SURFACE = omarchyLoadSurface(path, 16, 16, true)) {
      cairo_surface_destroy(SURFACE);
      slot->second = true;
    }
  return slot->second;
}

// The image for a window, or nothing when there is none to draw.
static std::string frameImage(const bool focused) {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  const std::string IMAGE = CONFIG.frameImage->value(), INACTIVE = CONFIG.frameImageInactive->value();
  if (!imageSide() || !loads(IMAGE))
    return "";
  return !focused && loads(INACTIVE) ? INACTIVE : IMAGE;
}

COmarchyFloatingFrame::COmarchyFloatingFrame(PHLWINDOW window) : IHyprWindowDecoration(window), m_pWindow(window) {}

COmarchyFloatingFrame::~COmarchyFloatingFrame() {
  if (g_pOmarchyFloatingGlobalState)
    std::erase(g_pOmarchyFloatingGlobalState->frames, m_self);
}

int COmarchyFloatingFrame::size() {
  const auto &STATE = g_pOmarchyFloatingGlobalState;
  const auto PWINDOW = m_pWindow.lock();
  if (!PWINDOW || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault() || frameImage(true).empty())
    return 0;
  const auto &PROPS = PWINDOW->m_ruleApplicator->m_otherProps.props;
  if (PROPS.contains(STATE->noframeRuleIdx) && truthy(PROPS.at(STATE->noframeRuleIdx)->effect))
    return 0;
  return frameSize();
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
  return box.translate(PWINDOW->presentation().floatingOffset());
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

// Cuts the frame of the smallest window that has a straight stretch of every
// edge into the eight pieces drawn around any window. The corner pieces reach
// past the curve of the window's own corners, where they show the image's middle.
static SOmarchyFloatingFrameTextures buildFrame(const std::string &path, const int px, const int tile, const int rounding, const double power) {
  SOmarchyFloatingFrameTextures frame;

  if (tile + px * 2 > MAX_DRAWN_SIDE)
    return frame;
  const auto ART = omarchyLoadSurface(path, tile + px * 2, tile + px * 2, true);
  if (!ART)
    return frame;

  // A whole number of tiles between the corners, so both ends start on one, and
  // one of them clear of the curve of both.
  const int CORNER = px + rounding;
  const int CURVED = (rounding + tile - 1) / tile;
  const int MIDDLE = tile * (CURVED * 2 + 1);
  const int SIDE = px * 2 + MIDDLE;

  const auto cut = [&](const int x, const int y, const int w, const int h) {
    const auto PIECE = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    const auto CR = cairo_create(PIECE);
    cairo_translate(CR, -x, -y);

    // The first corner, the repeated middle and the last corner, both ways:
    // where each is in the image and in the frame.
    const int FROM[] = {0, px, px + tile}, SPAN[] = {px, tile, px}, TO[] = {0, px, px + MIDDLE}, LENGTH[] = {px, MIDDLE, px};
    for (int row = 0; row < 3; ++row)
      for (int column = 0; column < 3; ++column) {
        const auto PART = cairo_surface_create_for_rectangle(ART, FROM[column], FROM[row], SPAN[column], SPAN[row]);
        cairo_set_source_surface(CR, PART, TO[column], TO[row]);
        cairo_pattern_set_extend(cairo_get_source(CR), CAIRO_EXTEND_REPEAT);
        cairo_pattern_set_filter(cairo_get_source(CR), CAIRO_FILTER_NEAREST);
        cairo_rectangle(CR, TO[column], TO[row], LENGTH[column], LENGTH[row]);
        cairo_fill(CR);
        cairo_surface_destroy(PART);
      }

    // Rounded like the window outside, and open inside, a pixel under the
    // window so no light gets through along the curve.
    const int UNDER = rounding > 0 ? 1 : 0;
    if (rounding > 0) {
      cairo_set_operator(CR, CAIRO_OPERATOR_DEST_IN);
      cairo_set_source_rgba(CR, 1, 1, 1, 1);
      roundedPath(CR, 0, 0, SIDE, SIDE, CORNER, power);
      cairo_fill(CR);
    }
    cairo_set_operator(CR, CAIRO_OPERATOR_CLEAR);
    roundedPath(CR, px + UNDER, px + UNDER, SIDE - (px + UNDER) * 2, SIDE - (px + UNDER) * 2, std::max(0, rounding - UNDER), power);
    cairo_fill(CR);

    cairo_destroy(CR);
    cairo_surface_flush(PIECE);
    const auto TEXTURE = omarchyCreateTexture(PIECE);
    cairo_surface_destroy(PIECE);
    return TEXTURE;
  };

  const int FAR = SIDE - CORNER, STRAIGHT = px + CURVED * tile;
  frame.corners = {cut(0, 0, CORNER, CORNER), cut(FAR, 0, CORNER, CORNER), cut(0, FAR, CORNER, CORNER), cut(FAR, FAR, CORNER, CORNER)};
  frame.edges = {cut(STRAIGHT, 0, tile, px), cut(STRAIGHT, SIDE - px, tile, px), cut(0, STRAIGHT, px, tile), cut(SIDE - px, STRAIGHT, px, tile)};
  cairo_surface_destroy(ART);

  const auto made = [](const auto &texture) { return texture && texture->m_texID != 0; };
  if (std::ranges::all_of(frame.corners, made) && std::ranges::all_of(frame.edges, made))
    frame.tile = tile;
  frame.bytes = size_t(4) * 4 * (size_t(CORNER) * CORNER + size_t(tile) * px);
  return frame;
}

static const SOmarchyFloatingFrameTextures &frameTextures(const std::string &path, const int px, const int rounding, const double power) {
  const auto &CONFIG = g_pOmarchyFloatingGlobalState->config;
  const int TILE = std::max(1, int(std::round(double(px) * CONFIG.frameRepeat->value() / CONFIG.frameSlice->value())));

  auto &cache = g_pOmarchyFloatingGlobalState->frameTextures;
  const auto KEY = std::format("{}:{}:{}:{}:{}", px, TILE, rounding, power, path);
  // One for each image, monitor scale and rounding in use, so this many are
  // mostly of a rounding that is being changed.
  if (!cache.contains(KEY)) {
    size_t bytes = 0;
    for (const auto &[_, frame] : cache)
      bytes += frame.bytes;
    if (cache.size() >= 32 || bytes > MAX_CACHE_BYTES)
      cache.clear();
  }
  const auto [slot, fresh] = cache.try_emplace(KEY);
  if (fresh || (slot->second.tile && slot->second.corners[0]->m_texID == 0))
    slot->second = buildFrame(path, px, TILE, rounding, power);
  return slot->second;
}

void COmarchyFloatingFrame::renderPass(Render::CRenderContext &ctx, PHLMONITOR monitor, const float a) {
  const auto PWINDOW = m_pWindow.lock();
  const auto GLOBAL = boxGlobal();
  if (!PWINDOW || GLOBAL.w < 1 || GLOBAL.h < 1)
    return;

  // Both rounded to whole pixels on their own, as the window inside is, so at a
  // fractional scale an edge can be a pixel wider or narrower than the next.
  CBox outer = GLOBAL, inner = GLOBAL;
  inner.expand(-m_iLastSize);
  for (auto *box : {&outer, &inner})
    box->translate(-monitor->m_position).scale(monitor->m_scale).round();

  const auto RADIUS = PWINDOW->presentation().rounding();
  if (inner.w < 1 || inner.h < 1)
    return;
  // A window too small for its rounding is as round as it can be.
  const int WANTED = RADIUS > 0 ? std::round((RADIUS + PWINDOW->presentation().borderSize()) * monitor->m_scale) : 0;
  const int ROUNDING = std::min<int>(WANTED, std::min(inner.w, inner.h) / 2);

  const auto IMAGE = frameImage(PWINDOW == Desktop::focusState()->window());
  if (IMAGE.empty())
    return;
  const auto &FRAME = frameTextures(IMAGE, std::max(1, int(std::round(m_iLastSize * monitor->m_scale))), ROUNDING, PWINDOW->presentation().roundingPower());
  if (!FRAME.tile)
    return;

  // Where the first corner, the edge between and the last corner start and end.
  const double X[] = {outer.x, inner.x + ROUNDING, inner.x + inner.w - ROUNDING, outer.x + outer.w};
  const double Y[] = {outer.y, inner.y + ROUNDING, inner.y + inner.h - ROUNDING, outer.y + outer.h};
  for (int i = 0; i < 4; ++i) {
    const int COLUMN = i % 2 * 2, ROW = i / 2 * 2;
    g_pHyprOpenGL->renderTexture(ctx, FRAME.corners[i], {X[COLUMN], Y[ROW], X[COLUMN + 1] - X[COLUMN], Y[ROW + 1] - Y[ROW]}, {.a = a});
  }

  // A whole number of tiles fits between the corners, stretched a touch to do
  // so. A corner piece covers the start of the first and the end of the last.
  const auto edge = [&](const SP<Render::ITexture> &texture, const CBox &box, const bool across) {
    const double LENGTH = across ? box.w : box.h;
    if (LENGTH < 1)
      return;
    const double FROM = double(ROUNDING) / FRAME.tile;
    const double TO = std::max(std::ceil(FROM * 2 + 0.01), std::round((LENGTH + ROUNDING * 2) / FRAME.tile)) - FROM;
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
  const double RIGHT = inner.x + inner.w, BOTTOM = inner.y + inner.h;
  edge(FRAME.edges[0], {X[1], outer.y, X[2] - X[1], inner.y - outer.y}, true);
  edge(FRAME.edges[1], {X[1], BOTTOM, X[2] - X[1], Y[3] - BOTTOM}, true);
  edge(FRAME.edges[2], {outer.x, Y[1], inner.x - outer.x, Y[2] - Y[1]}, false);
  edge(FRAME.edges[3], {RIGHT, Y[1], X[3] - RIGHT, Y[2] - Y[1]}, false);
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
  return DECO->boxGlobal().translate(-MONITOR->m_position).expand(2);
}
