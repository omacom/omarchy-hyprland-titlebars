#include "trafficLight.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace {

int g_failures = 0;

void expect(const bool cond, const char *expr, const int line) {
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << expr << '\n';
    ++g_failures;
  }
}

#define EXPECT(expr) expect((expr), #expr, __LINE__)

struct Pixel {
  uint8_t a = 0;
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
};

Pixel readPixel(cairo_surface_t *surface, const int x, const int y) {
  const int stride = cairo_image_surface_get_stride(surface);
  const auto *data = cairo_image_surface_get_data(surface);
  const uint32_t px = *reinterpret_cast<const uint32_t *>(data + y * stride + x * 4);
  return {
      .a = static_cast<uint8_t>((px >> 24) & 0xFF),
      .r = static_cast<uint8_t>((px >> 16) & 0xFF),
      .g = static_cast<uint8_t>((px >> 8) & 0xFF),
      .b = static_cast<uint8_t>(px & 0xFF),
  };
}

void testConfigAndOpacity() {
  EXPECT(!OMARCHY_DEFAULT_TRAFFIC_LIGHT_BUTTONS);
  EXPECT(OMARCHY_DEFAULT_BUTTON_ROUNDING == -1);
  EXPECT(!omarchyUseTrafficLightStyle(OMARCHY_DEFAULT_TRAFFIC_LIGHT_BUTTONS));
  EXPECT(!omarchyUseTrafficLightStyle(false));
  EXPECT(omarchyUseTrafficLightStyle(true));

  EXPECT(OMARCHY_DEFAULT_INACTIVE_TITLE_OPACITY == 1.0F);
  EXPECT(omarchyTitleOpacity(true, 1.0F) == 1.0F);
  EXPECT(omarchyTitleOpacity(false, 1.0F) == 1.0F);
  EXPECT(omarchyTitleOpacity(true, 0.45F) == 1.0F);
  EXPECT(std::abs(omarchyTitleOpacity(false, 0.45F) - 0.45F) < 1e-6F);
  EXPECT(omarchyClampInactiveTitleOpacity(-0.5F) == 0.0F);
  EXPECT(omarchyClampInactiveTitleOpacity(2.5F) == 1.0F);
  EXPECT(omarchyClampInactiveTitleOpacity(std::numeric_limits<float>::quiet_NaN()) == 1.0F);
  EXPECT(omarchyClampInactiveTitleOpacity(std::numeric_limits<float>::infinity()) == 1.0F);
  EXPECT(omarchyClampInactiveTitleOpacity(-std::numeric_limits<float>::infinity()) == 0.0F);
}

void testGlyphRecognition() {
  EXPECT(omarchyParseTrafficLightGlyph("close") == EOmarchyTrafficLightGlyph::Close);
  EXPECT(omarchyParseTrafficLightGlyph("minimize") == EOmarchyTrafficLightGlyph::Minimize);
  EXPECT(omarchyParseTrafficLightGlyph("zoom") == EOmarchyTrafficLightGlyph::Zoom);
  EXPECT(omarchyParseTrafficLightGlyph("fullscreen") == EOmarchyTrafficLightGlyph::Fullscreen);

  // Unknown or text fallback icons must return None.
  EXPECT(omarchyParseTrafficLightGlyph("") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("Close") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("maximize") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("tile") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("×") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("−") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("+") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyParseTrafficLightGlyph("★") == EOmarchyTrafficLightGlyph::None);

  // Resolution order: shape takes precedence; empty shape falls back to icon;
  // unknown shape stays None so legacy drawButtonShape/text fallback can run.
  EXPECT(omarchyResolveTrafficLightGlyph("", "close") == EOmarchyTrafficLightGlyph::Close);
  EXPECT(omarchyResolveTrafficLightGlyph("", "minimize") == EOmarchyTrafficLightGlyph::Minimize);
  EXPECT(omarchyResolveTrafficLightGlyph("", "zoom") == EOmarchyTrafficLightGlyph::Zoom);
  EXPECT(omarchyResolveTrafficLightGlyph("", "fullscreen") == EOmarchyTrafficLightGlyph::Fullscreen);
  EXPECT(omarchyResolveTrafficLightGlyph("", "×") == EOmarchyTrafficLightGlyph::None);
  EXPECT(omarchyResolveTrafficLightGlyph("fullscreen", "+") == EOmarchyTrafficLightGlyph::Fullscreen);
  EXPECT(omarchyResolveTrafficLightGlyph("maximize", "close") == EOmarchyTrafficLightGlyph::None);
}

void testHoverGroupAndInactiveState() {
  const std::vector<SOmarchyButtonRect> buttons = {
      // Three left traffic lights: x in [10,22), [30,42), [50,62), y in [9,21)
      {.right = false, .x = 10.0, .y = 9.0, .size = 12.0},
      {.right = false, .x = 30.0, .y = 9.0, .size = 12.0},
      {.right = false, .x = 50.0, .y = 9.0, .size = 12.0},
      // Separate right-aligned button: x in [578,590), y in [9,21)
      {.right = true, .x = 578.0, .y = 9.0, .size = 12.0},
  };

  const std::vector<bool> leftGroup = {true, true, true, false};
  const std::vector<bool> rightOnly = {false, false, false, true};
  const std::vector<bool> none4(4, false);

  // Hovering first left light lights up the left group only.
  EXPECT(omarchyTrafficHoveredButtons(buttons, 15.0, 15.0) == leftGroup);

  // Hovering the inter-light padding gap between light 1 and light 2 keeps the left group hovered.
  EXPECT(omarchyTrafficHoveredButtons(buttons, 26.0, 15.0) == leftGroup);

  // Outside the group vertically or horizontally clears hover.
  EXPECT(omarchyTrafficHoveredButtons(buttons, 15.0, 8.9) == none4);
  EXPECT(omarchyTrafficHoveredButtons(buttons, 15.0, 21.0) == none4);
  EXPECT(omarchyTrafficHoveredButtons(buttons, 9.9, 15.0) == none4);
  EXPECT(omarchyTrafficHoveredButtons(buttons, 62.0, 15.0) == none4);
  EXPECT(omarchyTrafficHoveredButtons(buttons, 300.0, 15.0) == none4);
  EXPECT(omarchyTrafficHoveredButtons(buttons, std::numeric_limits<double>::quiet_NaN(), 15.0) == none4);

  // Hovering right button does not activate left traffic-light group.
  EXPECT(omarchyTrafficHoveredButtons(buttons, 584.0, 15.0) == rightOnly);

  // Light A / image / Light B on the same side: hovering A activates only A,
  // hovering B activates only B, and hovering the image or adjacent gaps activates neither.
  const std::vector<SOmarchyButtonRect> splitLeft = {
      {.right = false, .x = 10.0, .y = 9.0, .size = 12.0, .trafficLight = true},
      {.right = false, .x = 30.0, .y = 9.0, .size = 12.0, .trafficLight = false},
      {.right = false, .x = 50.0, .y = 9.0, .size = 12.0, .trafficLight = true},
  };
  const std::vector<bool> onlyA = {true, false, false};
  const std::vector<bool> onlyB = {false, false, true};
  const std::vector<bool> none3(3, false);

  EXPECT(omarchyTrafficHoveredButtons(splitLeft, 15.0, 15.0) == onlyA);
  EXPECT(omarchyTrafficHoveredButtons(splitLeft, 26.0, 15.0) == none3);
  EXPECT(omarchyTrafficHoveredButtons(splitLeft, 36.0, 15.0) == none3);
  EXPECT(omarchyTrafficHoveredButtons(splitLeft, 46.0, 15.0) == none3);
  EXPECT(omarchyTrafficHoveredButtons(splitLeft, 56.0, 15.0) == onlyB);

  // A non-light (e.g. image-only) button between traffic lights splits the hover
  // runs into independent per-run hover states: adjacent lights activate together
  // (including their padding gap), while separated lights on the same side do not
  // activate each other.
  const std::vector<SOmarchyButtonRect> mixed = {
      // Two adjacent left traffic lights: x in [10,22), [30,42)
      {.right = false, .x = 10.0, .y = 9.0, .size = 12.0, .trafficLight = true},
      {.right = false, .x = 30.0, .y = 9.0, .size = 12.0, .trafficLight = true},
      // Image-only button between light 2 and light 3: x in [50,62)
      {.right = false, .x = 50.0, .y = 9.0, .size = 12.0, .trafficLight = false},
      // Third left traffic light after the image button: x in [70,82)
      {.right = false, .x = 70.0, .y = 9.0, .size = 12.0, .trafficLight = true},
      // Right side in layout order (right-to-left): light, image button, light
      {.right = true, .x = 578.0, .y = 9.0, .size = 12.0, .trafficLight = true},
      {.right = true, .x = 558.0, .y = 9.0, .size = 12.0, .trafficLight = false},
      {.right = true, .x = 538.0, .y = 9.0, .size = 12.0, .trafficLight = true},
  };

  const std::vector<bool> mixedLeftPair  = {true, true, false, false, false, false, false};
  const std::vector<bool> mixedLeftSolo  = {false, false, false, true, false, false, false};
  const std::vector<bool> mixedRightOuter = {false, false, false, false, true, false, false};
  const std::vector<bool> mixedRightInner = {false, false, false, false, false, false, true};
  const std::vector<bool> none7(7, false);

  EXPECT(omarchyTrafficHoveredButtons(mixed, 15.0, 15.0) == mixedLeftPair);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 26.0, 15.0) == mixedLeftPair);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 36.0, 15.0) == mixedLeftPair);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 46.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 56.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 66.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 76.0, 15.0) == mixedLeftSolo);

  EXPECT(omarchyTrafficHoveredButtons(mixed, 584.0, 15.0) == mixedRightOuter);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 574.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 564.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 554.0, 15.0) == none7);
  EXPECT(omarchyTrafficHoveredButtons(mixed, 544.0, 15.0) == mixedRightInner);

  // Unfocused color + hover reveal behavior.
  EXPECT(omarchyTrafficLightUseInactiveColor(false, false, true));
  EXPECT(!omarchyTrafficLightUseInactiveColor(false, true, true));
  EXPECT(!omarchyTrafficLightUseInactiveColor(true, false, true));
  EXPECT(!omarchyTrafficLightUseInactiveColor(false, false, false));

  EXPECT(!omarchyShouldShowTrafficLightGlyph(true, false));
  EXPECT(omarchyShouldShowTrafficLightGlyph(true, true));
  EXPECT(omarchyShouldShowTrafficLightGlyph(false, false));
  EXPECT(omarchyShouldShowTrafficLightGlyph(false, true));
}

void testMetricsAndCirclePixels() {
  EXPECT(omarchyTrafficLightMetrics(0.0F, 1.0F).surfaceSize == 0);
  EXPECT(omarchyTrafficLightMetrics(12.0F, 0.0F).surfaceSize == 0);
  EXPECT(omarchyTrafficLightMetrics(-12.0F, 1.0F).surfaceSize == 0);

  const auto m1x = omarchyTrafficLightMetrics(12.0F, 1.0F);
  EXPECT(m1x.pixelDiameter == 12);
  EXPECT(m1x.surfaceSize == 14);
  EXPECT(std::abs(m1x.center - 7.0) < 1e-9);
  EXPECT(std::abs(m1x.radius - 6.0) < 1e-9);

  const auto m125 = omarchyTrafficLightMetrics(12.0F, 1.25F);
  EXPECT(m125.pixelDiameter == 15);
  EXPECT(m125.surfaceSize == 17);
  EXPECT(std::abs(m125.center - 8.5) < 1e-9);

  const auto m133 = omarchyTrafficLightMetrics(12.0F, 1.3333334F);
  EXPECT(m133.pixelDiameter == 16);
  EXPECT(m133.surfaceSize == 18);

  const auto m15 = omarchyTrafficLightMetrics(12.0F, 1.5F);
  EXPECT(m15.pixelDiameter == 18);
  EXPECT(m15.surfaceSize == 20);
  EXPECT(std::abs(m15.center - 10.0) < 1e-9);
  EXPECT(std::abs(m15.radius - 9.0) < 1e-9);

  const SOmarchyRGBA macRed{0xFF / 255.0, 0x5F / 255.0, 0x57 / 255.0, 1.0};
  const SOmarchyRGBA noBorder{};

  for (const float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
    cairo_surface_t *surface = omarchyDrawTrafficLightCircle(12.0F, scale, macRed, 0.0F, noBorder);
    EXPECT(surface != nullptr);
    if (!surface)
      continue;

    const int w = cairo_image_surface_get_width(surface);
    const int h = cairo_image_surface_get_height(surface);
    EXPECT(w == h);
    EXPECT(w == omarchyTrafficLightMetrics(12.0F, scale).surfaceSize);

    // 1px transparent outer border prevents clipping and GL texture edge bleed.
    for (int i = 0; i < w; ++i) {
      EXPECT(readPixel(surface, i, 0).a == 0);
      EXPECT(readPixel(surface, i, h - 1).a == 0);
      EXPECT(readPixel(surface, 0, i).a == 0);
      EXPECT(readPixel(surface, w - 1, i).a == 0);
    }

    // Inner bounding-box corners must be transparent (circle, not square).
    EXPECT(readPixel(surface, 1, 1).a == 0);
    EXPECT(readPixel(surface, w - 2, 1).a == 0);
    EXPECT(readPixel(surface, 1, h - 2).a == 0);
    EXPECT(readPixel(surface, w - 2, h - 2).a == 0);

    // Center pixel must be opaque macOS red.
    const Pixel center = readPixel(surface, w / 2, h / 2);
    EXPECT(center.a == 255);
    EXPECT(center.r == 0xFF);
    EXPECT(center.g == 0x5F);
    EXPECT(center.b == 0x57);

    // Exact 4-way and diagonal symmetry, plus smooth anti-aliased edge pixels.
    int aaCount = 0;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const uint8_t a = readPixel(surface, x, y).a;
        const uint8_t ax = readPixel(surface, w - 1 - x, y).a;
        const uint8_t ay = readPixel(surface, x, h - 1 - y).a;
        const uint8_t at = readPixel(surface, y, x).a;
        // Cairo/Pixman subpixel scanline rounding can vary by a few alpha levels across quadrants.
        EXPECT(std::abs(int(a) - int(ax)) <= 20);
        EXPECT(std::abs(int(a) - int(ay)) <= 20);
        EXPECT(std::abs(int(a) - int(at)) <= 20);
        if (a > 0 && a < 255)
          ++aaCount;
      }
    }
    EXPECT(aaCount > 0);

    cairo_surface_destroy(surface);
  }

  // Circle with a translucent rim keeps fill at center and darkens perimeter.
  const SOmarchyRGBA rim{0.0, 0.0, 0.0, 0.25};
  cairo_surface_t *rimmed = omarchyDrawTrafficLightCircle(12.0F, 1.5F, macRed, 1.0F, rim);
  EXPECT(rimmed != nullptr);
  if (rimmed) {
    const int w = cairo_image_surface_get_width(rimmed);
    const Pixel center = readPixel(rimmed, w / 2, w / 2);
    const Pixel edge = readPixel(rimmed, 1, w / 2);
    EXPECT(center.a == 255);
    EXPECT(center.r == 0xFF);
    EXPECT(edge.a > 220);
    EXPECT(edge.a > 0 && (int(edge.r) * 255 / int(edge.a)) < int(center.r) - 30);
    cairo_surface_destroy(rimmed);
  }

  // Circle with an opaque rim draws pure border color on the ring and fill at center.
  const SOmarchyRGBA blueBorder{0.0, 0.0, 1.0, 1.0};
  cairo_surface_t *opaqueRim = omarchyDrawTrafficLightCircle(12.0F, 1.5F, macRed, 2.0F, blueBorder);
  EXPECT(opaqueRim != nullptr);
  if (opaqueRim) {
    const int w = cairo_image_surface_get_width(opaqueRim);
    const Pixel center = readPixel(opaqueRim, w / 2, w / 2);
    const Pixel ring = readPixel(opaqueRim, 2, w / 2);
    EXPECT(center.a == 255 && center.r == 0xFF && center.b == 0x57);
    EXPECT(ring.a == 255 && ring.r == 0 && ring.b == 255);
    cairo_surface_destroy(opaqueRim);
  }

  // Opaque rim with transparent fill keeps center completely transparent.
  const SOmarchyRGBA clearFill{0.0, 0.0, 0.0, 0.0};
  cairo_surface_t *hollowRim = omarchyDrawTrafficLightCircle(12.0F, 1.5F, clearFill, 2.0F, blueBorder);
  EXPECT(hollowRim != nullptr);
  if (hollowRim) {
    const int w = cairo_image_surface_get_width(hollowRim);
    const Pixel center = readPixel(hollowRim, w / 2, w / 2);
    const Pixel ring = readPixel(hollowRim, 2, w / 2);
    const Pixel margin = readPixel(hollowRim, 0, w / 2);
    EXPECT(center.a == 0 && center.r == 0 && center.g == 0 && center.b == 0);
    EXPECT(ring.a == 255 && ring.r == 0 && ring.g == 0 && ring.b == 255);
    EXPECT(margin.a == 0);
    cairo_surface_destroy(hollowRim);
  }

  // Opaque rim with translucent fill preserves center alpha instead of turning opaque.
  const SOmarchyRGBA halfRed{1.0, 0.0, 0.0, 0.5};
  cairo_surface_t *translucentRim = omarchyDrawTrafficLightCircle(12.0F, 1.5F, halfRed, 2.0F, blueBorder);
  EXPECT(translucentRim != nullptr);
  if (translucentRim) {
    const int w = cairo_image_surface_get_width(translucentRim);
    const Pixel center = readPixel(translucentRim, w / 2, w / 2);
    const Pixel ring = readPixel(translucentRim, 2, w / 2);
    EXPECT(std::abs(int(center.a) - 128) <= 2);
    EXPECT(std::abs(int(center.r) - 128) <= 2);
    EXPECT(center.g == 0 && center.b == 0);
    EXPECT(ring.a == 255 && ring.r == 0 && ring.g == 0 && ring.b == 255);
    cairo_surface_destroy(translucentRim);
  }
}

void testVectorGlyphPixels() {
  const SOmarchyRGBA dark{0.0, 0.0, 0.0, 1.0};
  EXPECT(omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::None, 12.0F, 1.0F, dark) == nullptr);
  EXPECT(omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::Close, 12.0F, 1.0F, {0, 0, 0, 0}) == nullptr);

  for (const float scale : {1.0F, 1.5F}) {
    const auto m = omarchyTrafficLightMetrics(12.0F, scale);
    const int w = m.surfaceSize;
    const int mid = w / 2;

    // Close: ink at center and along both diagonals, clear at outer margin.
    if (cairo_surface_t *s = omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::Close, 12.0F, scale, dark)) {
      EXPECT(readPixel(s, mid, mid).a > 180);
      const int diagOffset = static_cast<int>(std::round(m.scaledDiameter * 0.16));
      EXPECT(readPixel(s, mid - diagOffset, mid - diagOffset).a > 120);
      EXPECT(readPixel(s, mid + diagOffset - 1, mid - diagOffset).a > 120);
      EXPECT(readPixel(s, mid - diagOffset, mid + diagOffset - 1).a > 120);
      EXPECT(readPixel(s, mid + diagOffset - 1, mid + diagOffset - 1).a > 120);
      EXPECT(readPixel(s, mid, 1).a == 0);
      EXPECT(readPixel(s, 0, mid).a == 0);
      cairo_surface_destroy(s);
    } else {
      EXPECT(false);
    }

    // Minimize: horizontal bar through center, empty well above and below.
    if (cairo_surface_t *s = omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::Minimize, 12.0F, scale, dark)) {
      EXPECT(readPixel(s, mid, mid).a > 140);
      const int arm = static_cast<int>(std::round(m.scaledDiameter * 0.2));
      EXPECT(readPixel(s, mid - arm, mid).a > 120);
      EXPECT(readPixel(s, mid + arm - 1, mid).a > 120);
      EXPECT(readPixel(s, mid, 2).a == 0);
      EXPECT(readPixel(s, mid, w - 3).a == 0);
      cairo_surface_destroy(s);
    } else {
      EXPECT(false);
    }

    // Zoom: plus sign with both horizontal and vertical arms, empty at corners.
    if (cairo_surface_t *s = omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::Zoom, 12.0F, scale, dark)) {
      EXPECT(readPixel(s, mid, mid).a > 180);
      const int arm = static_cast<int>(std::round(m.scaledDiameter * 0.2));
      EXPECT(readPixel(s, mid - arm, mid).a > 120);
      EXPECT(readPixel(s, mid + arm - 1, mid).a > 120);
      EXPECT(readPixel(s, mid, mid - arm).a > 120);
      EXPECT(readPixel(s, mid, mid + arm - 1).a > 120);
      EXPECT(readPixel(s, 2, 2).a == 0);
      EXPECT(readPixel(s, w - 3, w - 3).a == 0);
      cairo_surface_destroy(s);
    } else {
      EXPECT(false);
    }

    // Fullscreen: diagonal gap at center, filled opposing top-right & bottom-left triangles.
    if (cairo_surface_t *s = omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph::Fullscreen, 12.0F, scale, dark)) {
      EXPECT(readPixel(s, mid, mid).a == 0);
      const int triOffset = static_cast<int>(std::round(m.scaledDiameter * 0.14));
      EXPECT(readPixel(s, mid + triOffset - 1, mid - triOffset).a > 180);
      EXPECT(readPixel(s, mid - triOffset, mid + triOffset - 1).a > 180);
      // Opposite corners (top-left, bottom-right) stay empty.
      EXPECT(readPixel(s, 2, 2).a == 0);
      EXPECT(readPixel(s, w - 3, w - 3).a == 0);
      // 180-degree rotational symmetry.
      for (int y = 0; y < w; ++y) {
        for (int x = 0; x < w; ++x) {
          const uint8_t a = readPixel(s, x, y).a;
          const uint8_t rot = readPixel(s, w - 1 - x, w - 1 - y).a;
          EXPECT(std::abs(int(a) - int(rot)) <= 20);
        }
      }
      cairo_surface_destroy(s);
    } else {
      EXPECT(false);
    }
  }
}

} // namespace

int main() {
  testConfigAndOpacity();
  testGlyphRecognition();
  testHoverGroupAndInactiveState();
  testMetricsAndCirclePixels();
  testVectorGlyphPixels();

  if (g_failures > 0) {
    std::cerr << g_failures << " assertion(s) failed.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
