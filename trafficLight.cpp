#include "trafficLight.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

bool omarchyUseTrafficLightStyle(const bool trafficLightButtons) { return trafficLightButtons; }

float omarchyClampInactiveTitleOpacity(const float opacity) {
  if (std::isnan(opacity))
    return OMARCHY_DEFAULT_INACTIVE_TITLE_OPACITY;
  return std::clamp(opacity, 0.0F, 1.0F);
}

float omarchyTitleOpacity(const bool focused, const float inactiveOpacity) {
  return focused ? 1.0F : omarchyClampInactiveTitleOpacity(inactiveOpacity);
}

EOmarchyTrafficLightGlyph omarchyParseTrafficLightGlyph(const std::string_view name) {
  if (name == "close")
    return EOmarchyTrafficLightGlyph::Close;
  if (name == "minimize")
    return EOmarchyTrafficLightGlyph::Minimize;
  if (name == "zoom")
    return EOmarchyTrafficLightGlyph::Zoom;
  if (name == "fullscreen")
    return EOmarchyTrafficLightGlyph::Fullscreen;
  return EOmarchyTrafficLightGlyph::None;
}

EOmarchyTrafficLightGlyph omarchyResolveTrafficLightGlyph(const std::string_view shape, const std::string_view icon) {
  if (const auto fromShape = omarchyParseTrafficLightGlyph(shape); fromShape != EOmarchyTrafficLightGlyph::None)
    return fromShape;
  if (shape.empty())
    return omarchyParseTrafficLightGlyph(icon);
  return EOmarchyTrafficLightGlyph::None;
}

SOmarchyTrafficLightMetrics omarchyTrafficLightMetrics(const float buttonSize, const float scale) {
  if (!std::isfinite(buttonSize) || !std::isfinite(scale) || buttonSize <= 0.0F || scale <= 0.0F)
    return {};

  const double scaledDiameter = std::max(1.0, static_cast<double>(buttonSize) * static_cast<double>(scale));
  // Bias slightly before ceil so fractional scales like 1.3333334 * 12 = 16.0000005
  // stay on the exact 16px grid instead of rounding up to 17px.
  const int pixelDiameter = std::max(1, static_cast<int>(std::ceil(scaledDiameter - 1e-4)));
  constexpr int PAD = 1;
  constexpr int MAX_SURFACE = 2048;
  const int surfaceSize = pixelDiameter + PAD * 2;
  if (surfaceSize > MAX_SURFACE)
    return {};

  return {
      .scaledDiameter = scaledDiameter,
      .pixelDiameter = pixelDiameter,
      .surfaceSize = surfaceSize,
      .center = static_cast<double>(surfaceSize) * 0.5,
      .radius = scaledDiameter * 0.5,
  };
}

std::vector<bool> omarchyTrafficHoveredButtons(const std::span<const SOmarchyButtonRect> buttons, const double cursorX, const double cursorY) {
  std::vector<bool> hovered(buttons.size(), false);
  if (!std::isfinite(cursorX) || !std::isfinite(cursorY))
    return hovered;

  struct SIndexedButton {
    std::size_t               index = 0;
    const SOmarchyButtonRect *rect  = nullptr;
  };

  std::vector<SIndexedButton> sides[2];
  for (std::size_t i = 0; i < buttons.size(); ++i) {
    const auto &button = buttons[i];
    if (!std::isfinite(button.x) || !std::isfinite(button.y) || !std::isfinite(button.size) || button.size <= 0.0)
      continue;
    sides[button.right ? 1 : 0].push_back({.index = i, .rect = &button});
  }

  for (auto &side : sides) {
    std::sort(side.begin(), side.end(), [](const SIndexedButton &a, const SIndexedButton &b) { return a.rect->x < b.rect->x; });

    std::vector<std::size_t> runIndices;
    double                   minX = 0.0;
    double                   minY = 0.0;
    double                   maxX = 0.0;
    double                   maxY = 0.0;

    const auto flushRun = [&]() {
      if (!runIndices.empty() && cursorX >= minX && cursorX < maxX && cursorY >= minY && cursorY < maxY) {
        for (const std::size_t idx : runIndices)
          hovered[idx] = true;
      }
      runIndices.clear();
    };

    for (const auto &entry : side) {
      if (!entry.rect->trafficLight) {
        flushRun();
        continue;
      }

      if (runIndices.empty()) {
        minX = entry.rect->x;
        minY = entry.rect->y;
        maxX = entry.rect->x + entry.rect->size;
        maxY = entry.rect->y + entry.rect->size;
      } else {
        minX = std::min(minX, entry.rect->x);
        minY = std::min(minY, entry.rect->y);
        maxX = std::max(maxX, entry.rect->x + entry.rect->size);
        maxY = std::max(maxY, entry.rect->y + entry.rect->size);
      }
      runIndices.push_back(entry.index);
    }
    flushRun();
  }

  return hovered;
}

bool omarchyTrafficLightUseInactiveColor(const bool focused, const bool groupHovered, const bool hasInactiveColor) {
  return !focused && !groupHovered && hasInactiveColor;
}

bool omarchyShouldShowTrafficLightGlyph(const bool iconOnHover, const bool groupHovered) { return !iconOnHover || groupHovered; }

cairo_surface_t *omarchyDrawTrafficLightCircle(const float buttonSize, const float scale, const SOmarchyRGBA &fill, const float borderSize,
                                               const SOmarchyRGBA &border) {
  const auto m = omarchyTrafficLightMetrics(buttonSize, scale);
  if (m.surfaceSize <= 0)
    return nullptr;

  const double stroke = borderSize > 0.0F && std::isfinite(borderSize) && border.a > 0.0
                            ? std::clamp(static_cast<double>(borderSize) * static_cast<double>(scale), 0.0, m.radius)
                            : 0.0;
  if (fill.a <= 0.0 && stroke <= 0.0)
    return nullptr;

  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m.surfaceSize, m.surfaceSize);
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(surface);
    return nullptr;
  }

  cairo_t *cr = cairo_create(surface);
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_BEST);

  constexpr double TAU = 2.0 * std::numbers::pi;

  if (stroke > 0.0 && border.a >= 0.999) {
    // Draw opaque rims as an outer disk, then replace the interior with SOURCE
    // so transparent/translucent fills preserve center alpha while never
    // fringing through the anti-aliased outer circumference.
    cairo_arc(cr, m.center, m.center, m.radius, 0.0, TAU);
    cairo_set_source_rgba(cr, border.r, border.g, border.b, border.a);
    cairo_fill(cr);

    if (m.radius > stroke) {
      cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
      cairo_arc(cr, m.center, m.center, m.radius - stroke, 0.0, TAU);
      cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill.a);
      cairo_fill(cr);
      cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    }
  } else {
    if (fill.a > 0.0) {
      cairo_arc(cr, m.center, m.center, m.radius, 0.0, TAU);
      cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill.a);
      cairo_fill(cr);
    }

    if (stroke > 0.0) {
      cairo_save(cr);
      cairo_arc(cr, m.center, m.center, m.radius, 0.0, TAU);
      cairo_clip(cr);
      cairo_arc(cr, m.center, m.center, m.radius - stroke * 0.5, 0.0, TAU);
      cairo_set_source_rgba(cr, border.r, border.g, border.b, border.a);
      cairo_set_line_width(cr, stroke);
      cairo_stroke(cr);
      cairo_restore(cr);
    }
  }

  cairo_destroy(cr);
  cairo_surface_flush(surface);
  return surface;
}

cairo_surface_t *omarchyDrawTrafficLightGlyph(const EOmarchyTrafficLightGlyph glyph, const float buttonSize, const float scale, const SOmarchyRGBA &color) {
  if (glyph == EOmarchyTrafficLightGlyph::None || color.a <= 0.0)
    return nullptr;

  const auto m = omarchyTrafficLightMetrics(buttonSize, scale);
  if (m.surfaceSize <= 0)
    return nullptr;

  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, m.surfaceSize, m.surfaceSize);
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(surface);
    return nullptr;
  }

  cairo_t *cr = cairo_create(surface);
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_BEST);
  cairo_arc(cr, m.center, m.center, m.radius, 0.0, 2.0 * std::numbers::pi);
  cairo_clip(cr);
  cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);

  const double d = m.scaledDiameter;
  const double c = m.center;
  const double stroke = std::max(1.0, d * 0.115);

  switch (glyph) {
    case EOmarchyTrafficLightGlyph::Close: {
      const double e = d * 0.21;
      cairo_set_line_width(cr, stroke);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      cairo_move_to(cr, c - e, c - e);
      cairo_line_to(cr, c + e, c + e);
      cairo_move_to(cr, c + e, c - e);
      cairo_line_to(cr, c - e, c + e);
      cairo_stroke(cr);
      break;
    }
    case EOmarchyTrafficLightGlyph::Minimize: {
      const double h = d * 0.26;
      cairo_set_line_width(cr, stroke);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      cairo_move_to(cr, c - h, c);
      cairo_line_to(cr, c + h, c);
      cairo_stroke(cr);
      break;
    }
    case EOmarchyTrafficLightGlyph::Zoom: {
      const double h = d * 0.25;
      cairo_set_line_width(cr, stroke);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      cairo_move_to(cr, c - h, c);
      cairo_line_to(cr, c + h, c);
      cairo_move_to(cr, c, c - h);
      cairo_line_to(cr, c, c + h);
      cairo_stroke(cr);
      break;
    }
    case EOmarchyTrafficLightGlyph::Fullscreen: {
      // Opposing top-right and bottom-left filled right triangles separated by
      // a diagonal gap, matching macOS's green fullscreen traffic light.
      const double a = d * 0.25;
      const double gap = std::max(1.0, d * 0.14);
      const double leg = std::clamp(2.0 * a - gap / std::numbers::sqrt2, 0.0, 2.0 * a);

      cairo_move_to(cr, c + a, c - a);
      cairo_line_to(cr, c + a - leg, c - a);
      cairo_line_to(cr, c + a, c - a + leg);
      cairo_close_path(cr);

      cairo_move_to(cr, c - a, c + a);
      cairo_line_to(cr, c - a + leg, c + a);
      cairo_line_to(cr, c - a, c + a - leg);
      cairo_close_path(cr);

      cairo_fill(cr);
      break;
    }
    case EOmarchyTrafficLightGlyph::None:
      break;
  }

  cairo_destroy(cr);
  cairo_surface_flush(surface);
  return surface;
}
