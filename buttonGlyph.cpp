#include "buttonGlyph.hpp"

#include <algorithm>
#include <cmath>

namespace {
  enum class EGlyph { NONE, CLOSE, MAXIMIZE, MINIMIZE };

  EGlyph glyphFor(const std::string &icon) {
    if (icon == "×" || icon == "✕" || icon == "x" || icon == "X")
      return EGlyph::CLOSE;
    if (icon == "□" || icon == "☐" || icon == "▢" || icon == "◻")
      return EGlyph::MAXIMIZE;
    if (icon == "−" || icon == "–" || icon == "-" || icon == "_" || icon == "—")
      return EGlyph::MINIMIZE;
    return EGlyph::NONE;
  }

  // The whole number nearest `ideal` with the parity of `like`, at least
  // `minimum`; a tie goes up.
  int nearestLike(double ideal, int like, int minimum) {
    int low = static_cast<int>(std::floor(ideal));
    if ((low - like) % 2 != 0)
      low--;
    const int PICK = ideal - low < low + 2 - ideal ? low : low + 2;
    return PICK >= minimum ? PICK : minimum + ((minimum - like) % 2 != 0);
  }
}

int omarchyButtonStroke(double scale) {
  // Bold, the same weight on every screen: 1.75 logical pixels, in whole
  // device pixels.
  return std::max(1, static_cast<int>(std::lround(1.75 * scale)));
}

int omarchyButtonPixels(double size, double scale) {
  return nearestLike(size * scale, omarchyButtonStroke(scale), 1);
}

int omarchyBarPixels(double height, double scale) {
  if (height <= 0)
    return 0;
  return nearestLike(height * scale, omarchyButtonStroke(scale), 1);
}

cairo_surface_t *omarchyButtonGlyph(const std::string &icon, double r, double g, double b, double a, int px, int stroke) {
  const auto GLYPH = glyphFor(icon);
  if (GLYPH == EGlyph::NONE || px < 4)
    return nullptr;

  // One box for all three signs, a little under half the button, of the
  // button's parity so its margins are equal; the stroke shares that parity
  // too, so the minus has as many rows above it as below.
  const int STROKE = std::max(1, stroke);
  const int box    = std::min(px, nearestLike(px * 0.46, px, 3 * STROKE));
  const int ORIGIN = (px - box) / 2;

  auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
  auto cr      = cairo_create(surface);
  cairo_set_source_rgba(cr, r, g, b, a);

  switch (GLYPH) {
    case EGlyph::MINIMIZE: {
      cairo_rectangle(cr, ORIGIN, (px - STROKE) / 2, box, STROKE);
      cairo_fill(cr);
      break;
    }
    case EGlyph::MAXIMIZE: {
      // The outline is the box with its inside cut out, so each edge is the
      // stroke's width of whole pixels.
      cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
      cairo_rectangle(cr, ORIGIN, ORIGIN, box, box);
      cairo_rectangle(cr, ORIGIN + STROKE, ORIGIN + STROKE, box - 2 * STROKE, box - 2 * STROKE);
      cairo_fill(cr);
      break;
    }
    case EGlyph::CLOSE: {
      // Both diagonals corner to corner of the same box, on the pixel grid like
      // the other two signs. A diagonal one stroke thick covers stroke x
      // sqrt(2) pixels of each row: a solid core, the largest odd run of whole
      // pixels, centered on the diagonal, with the rest shared evenly by the
      // pixel either side. So the sign carries the same weight of ink as the
      // square's and the minus's edges, and mirrors both ways.
      const double COVER = STROKE * std::sqrt(2.0);
      int          core  = static_cast<int>(std::floor(COVER));
      if (core % 2 == 0)
        core--;
      const int    REACH = (core - 1) / 2;
      const double SIDE  = std::min(1.0, (COVER - core) / 2.0);
      cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
      for (int y = 0; y < box; ++y) {
        for (int x = 0; x < box; ++x) {
          const auto coverage = [&](int off) { return off <= REACH ? 1.0 : off == REACH + 1 ? SIDE : 0.0; };
          const double ALPHA  = std::max(coverage(std::abs(x - y)), coverage(std::abs(x + y - (box - 1))));
          if (ALPHA <= 0)
            continue;
          cairo_set_source_rgba(cr, r, g, b, a * ALPHA);
          cairo_rectangle(cr, ORIGIN + x, ORIGIN + y, 1, 1);
          cairo_fill(cr);
        }
      }
      break;
    }
    case EGlyph::NONE: break;
  }

  cairo_destroy(cr);
  cairo_surface_flush(surface);
  return surface;
}
